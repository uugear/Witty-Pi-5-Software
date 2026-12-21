#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <time.h>

#include "wp5lib.h"


#define ADMIN_TURN_RPI_OFF      1
#define ADMIN_RPI_POWERING_OFF  2
#define ADMIN_RPI_REBOOTING     3

#define SHUTDOWN_CMD            "sudo shutdown -h now"

#define PID_FILE_PATH           "/run/wp5d.pid"


static volatile sig_atomic_t stop_requested = 0;
static volatile sig_atomic_t stop_signal = 0;

int i2c_dev = -1;


/**
 * Signal handler (async-signal-safe)
 */
void handle_signal(int signum) {
    stop_signal = signum;
    stop_requested = 1;
}


/**
 * Remove the PID file only if it still contains own_pid
 */
static void remove_pid_file_if_owned(pid_t own_pid) {
    FILE *fp = fopen(PID_FILE_PATH, "r");
    if (fp == NULL) {
        return;
    }
    char line[32];
    pid_t file_pid = 0;
    if (fgets(line, sizeof(line), fp) != NULL) {
        file_pid = (pid_t)atoi(line);
    }
    fclose(fp);
    if (file_pid == own_pid) {
        unlink(PID_FILE_PATH);
    }
}


/**
 * Main function
 */
int main(int argc, char *argv[]) {

    // Process --poweroff and --reboot before touching the PID file so we do not kill a running daemon
    for (int i = 1; i < argc; i ++) {
        if (strcmp(argv[i], "--poweroff") == 0) {
            i2c_set(-1, I2C_ADMIN_SHUTDOWN, ADMIN_RPI_POWERING_OFF);
            return 0;
        }
        if (strcmp(argv[i], "--reboot") == 0) {
            i2c_set(-1, I2C_ADMIN_SHUTDOWN, ADMIN_RPI_REBOOTING);
            return 0;
        }
    }

    // Check for existing instance
    FILE *fp;
    pid_t existing_pid;
    char line[10];
    fp = fopen(PID_FILE_PATH, "r");
    if (fp != NULL) {
        if (fgets(line, sizeof(line), fp) != NULL) {
            existing_pid = atoi(line);
            fclose(fp);

            if (existing_pid > 0 && existing_pid != getpid() && kill(existing_pid, 0) == 0) {
                if (kill(existing_pid, SIGINT) == 0) {
                    print_log("Sent SIGINT to PID=%d\n", existing_pid);
                    for (int wait_ms = 0; wait_ms < 2000 && kill(existing_pid, 0) == 0; wait_ms += 50) {
                        struct timespec ts = { .tv_sec = 0, .tv_nsec = 50000000L };
                        nanosleep(&ts, NULL);
                    }
                } else {
                    print_log("Sending SIGINT failed.\n");
                }
            } else {
                print_log("PID file is outdated, deleting it...\n", PID_FILE_PATH, existing_pid);
                unlink(PID_FILE_PATH);
            }
        } else {
            print_log("Can not read PID file, deleting it...\n", PID_FILE_PATH);
            fclose(fp);
            unlink(PID_FILE_PATH);
        }
    }

    // Save PID to file
    pid_t current_pid = getpid();
    print_log("Witty Pi 5 daemon V%s started. PID = %d\n", SOFTWARE_VERSION_STR, current_pid);
    fp = fopen(PID_FILE_PATH, "w");
    if (fp == NULL) {
        print_log("Can not write to PID file: %s\n", PID_FILE_PATH);
        exit(EXIT_FAILURE);
    }
    fprintf(fp, "%d", current_pid);
    fclose(fp);

    // Register async-signal-safe handlers for SIGINT and SIGTERM
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    // Print system information
    print_sys_info();
    
    // Print Raspberry Pi information
    print_pi_info();
    
    // Main loop
    i2c_dev = open_i2c_device();
    int cur_model = MODEL_UNKNOWN;
    while (!stop_requested) {
        sleep(1);
        if (stop_requested) {
            break;
        }
        
        // Try to connect Witty Pi
        int model = get_wittypi_model();
        if (model != cur_model && model > MODEL_UNKNOWN && model < wittypi_models_count) {
            cur_model = model;
            print_log("Connected to %s\n", wittypi_models[model]);
            
            // Synchronize time once
            DateTime dt;
            if (get_rtc_time(&dt) && is_time_valid(&dt)) {
                print_log("RTC has valid time, write RTC time into system...\n");
                if (rtc_to_system()) {
                    print_log("Done :)\n");
                } else {
                    print_log("Failed :(\n");
                }
            } else {
                print_log("RTC has invalid time, write system time into RTC...\n");
                if (system_to_rtc()) {
                    print_log("Done :)\n");
                } else {
                    print_log("Failed :(\n");
                }
            }
            
            // Print startup reason once
            int reason = get_startup_reason();
            print_log("Startup reason: %s\n", action_reasons[reason >= action_reasons_count ? ACTION_REASON_UNKNOWN : reason]);
        }
        if (model == MODEL_UNKNOWN) {   // Witty Pi not detected, retry later
            continue;
        }
       
        if (i2c_get(i2c_dev, I2C_ADMIN_SHUTDOWN) == ADMIN_TURN_RPI_OFF) {   // Poll for shutdown request / implicitly send heartbeat
            print_log("Detected shutdown request, clearing and shutdown...\n");
                    
            if (!i2c_set(i2c_dev, I2C_ADMIN_SHUTDOWN, 0)) {
                print_log("Failed clearing shutdown request.\n");
            }
            
            // Print shutdown reason
            int reason = get_shutdown_reason();
            print_log("Shutdown reason: %s\n", action_reasons[reason >= action_reasons_count ? ACTION_REASON_UNKNOWN : reason]);
            
            // Shutdown the system
            system(SHUTDOWN_CMD);
            break;
        }
    }
    
    // Clean up and exit
    if (stop_requested) {
        print_log("Caught signal %d\n", (int)stop_signal);
        print_log("Exit now.\n");
    }
    close_i2c_device(i2c_dev);
    remove_pid_file_if_owned(current_pid);
    return 0;
}
