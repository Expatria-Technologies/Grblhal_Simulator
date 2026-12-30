/*
  main.c - options of the virtual machine, in front of main() of the simulator
  (--wrap=main), see ../README.md

  On the first start this fills the folder with the SD card and runs setup.nc
  through the simulator to make the EEPROM: the settings of the plugins are only
  used after a restart.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "machine.h"
#include "web.h"
#include "../motion/steplog.h"
#include "eeprom.h"
#include "simulator.h"

extern int __real_main (int argc, char *argv[]);

char machine_state_file[512];

static uint8_t (*get_char)(void);

// A closed stdin must not stop the simulator when it is used over the network
static uint8_t get_char_no_eof (void)
{
    uint8_t c = get_char();

    return c == 0xFF ? 0 : c;
}

void machine_keep_running (void)
{
    get_char = sim.getchar;
    sim.getchar = get_char_no_eof;
}

static void usage (void)
{
    printf("Virtual CNC machine:\n"
      "    --machine <name>   : altmill (default) or billmill.\n"
      "    --web <port>       : start the machine, with a web server for the 3D view and a sender.\n"
      "    --data <folder>    : folder for the SD card, the settings and the state of the machine. default = machine, or the name of another machine\n"
      "    --reset            : start with a new machine: deletes the settings and restores the SD card.\n"
      "    --sender <folder>  : folder with flexisender.html, to test a working copy of FlexiSender.\n"
      "    --public           : accept connections from other computers.\n"
      "    --steps <file>     : write every step pulse to a file, for motion/plot.py. Also without --web.\n"
      "  The options of the simulator that make sense with --web are -t and -s.\n\n");
}

static bool copy_file (const char *from, const char *to)
{
    char data[8192];
    size_t n;
    FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
    bool ok = out != NULL;

    while(ok && (n = fread(data, 1, sizeof(data), in)) > 0)
        ok = fwrite(data, 1, n, out) == n;
    if(in)
        fclose(in);
    if(out)
        ok = fclose(out) == 0 && ok;

    return ok;
}

// Other files on the card are left alone
static bool fill_sd (const char *source, const char *sd)
{
    char from[1024], to[1024];
    struct dirent *entry;
    bool ok = true;
    DIR *dir = opendir(source);

    if(!dir)
        return false;
    while(ok && (entry = readdir(dir))) {
        if(*entry->d_name != '.') {
            snprintf(from, sizeof(from), "%s/%s", source, entry->d_name);
            snprintf(to, sizeof(to), "%s/%s", sd, entry->d_name);
            ok = copy_file(from, to);
        }
    }
    closedir(dir);

    return ok;
}

static bool first_run (char *program, char *eeprom, char *sd, const char *setup, const char *log)
{
    char line[256];
    int status;

    fflush(stdout);
    pid_t pid = fork();

    if(pid == 0) {
        steplog_close(); // it has the time of the machine itself
        char *args[] = { program, "-n", "-t", "0", "-b", "/dev/null", "-e", eeprom, "-d", sd, NULL };
        if(!freopen(setup, "r", stdin) || !freopen(log, "w", stdout))
            _exit(1);
        alarm(60);
        exit(__real_main(10, args));
    }
    if(pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status))
        return false;

    // Every line has to be accepted. The alarm at the end is normal: the machine is not homed
    bool ok = false;
    FILE *file = fopen(log, "r");
    while(file && fgets(line, sizeof(line), file)) {
        if(!strncmp(line, "ok", 2))
            ok = true;
        else if(!strncmp(line, "error:", 6) && ok) { // the first one is for the new EEPROM
            ok = false;
            break;
        }
    }
    if(file)
        fclose(file);

    return ok;
}

static void stop (int signum)
{
    platform_terminate(); // _exit() skips what gives the terminal back
    machine_save();
    eeprom_close();
    _exit(signum == SIGINT ? 0 : 128 + signum);
}

int __wrap_main (int argc, char *argv[])
{
    char *args[64], *data = NULL;
    const char *sd_files = MACHINE_SD_DIR, *setup = MACHINE_SETUP;
    static char sd[600], eeprom[600], new_eeprom[600], log[600];
    web_options_t web = { .web = MACHINE_WEB_DIR, .sender = MACHINE_SENDER_DIR };
    int n = 0, port = 0;
    bool reset = false;

    args[n++] = argv[0];
    for(int i = 1; i < argc && n < 50; i++) {
        bool more = i + 1 < argc;
        if(!strcmp(argv[i], "--web") && more)
            port = atoi(argv[++i]);
        else if(!strcmp(argv[i], "--machine") && more) {
            machine_model = NULL;
            i++;
            for(int k = 0; k < N_MACHINE_MODELS; k++) {
                if(!strcmp(argv[i], machine_models[k].id))
                    machine_model = &machine_models[k];
            }
            if(machine_model == NULL) {
                fprintf(stderr, "There is no machine %s, use altmill or billmill\n", argv[i]);
                return EXIT_FAILURE;
            }
        } else if(!strcmp(argv[i], "--data") && more)
            data = argv[++i];
        else if(!strcmp(argv[i], "--sender") && more)
            web.sender = argv[++i];
        else if(!strcmp(argv[i], "--steps") && more) {
            if(!steplog_open(argv[++i])) {
                fprintf(stderr, "%s: %s\n", argv[i], strerror(errno));
                return EXIT_FAILURE;
            }
        } else if(!strcmp(argv[i], "--reset"))
            reset = true;
        else if(!strcmp(argv[i], "--public"))
            web.public_ = true;
        else {
            if(!strcmp(argv[i], "-h"))
                usage();
            args[n++] = argv[i];
        }
    }

    if(port == 0) {
        args[n] = NULL;
        return __real_main(n, args);
    }

    if(machine_model != &machine_models[0]) {
        sd_files = BILLMILL_SD_DIR;
        setup = BILLMILL_SETUP;
    }
    if(data == NULL)
        data = machine_model == &machine_models[0] ? "machine" : (char *)machine_model->id;

    if(strlen(data) > 100) { // the simulator has little room for the name of the EEPROM file
        fprintf(stderr, "The path of the data folder is too long: %s\n", data);
        return EXIT_FAILURE;
    }

    snprintf(sd, sizeof(sd), "%s/sd", data);
    snprintf(eeprom, sizeof(eeprom), "%s/EEPROM.DAT", data);
    snprintf(new_eeprom, sizeof(new_eeprom), "%s/EEPROM.NEW", data);
    snprintf(log, sizeof(log), "%s/setup.log", data);
    snprintf(machine_state_file, sizeof(machine_state_file), "%s/MACHINE.DAT", data);

    // First, so that a second copy does not touch the files of the first one
    web.port = (uint16_t)port;
    web.sd = sd;
    if(port < 1 || port > 65535 || !web_listen(&web)) {
        fprintf(stderr, "Port %d cannot be opened: %s\n", port, strerror(errno));
        return EXIT_FAILURE;
    }

    if((mkdir(data, 0777) && errno != EEXIST) || (mkdir(sd, 0777) && errno != EEXIST)) {
        fprintf(stderr, "%s: %s\n", sd, strerror(errno));
        return EXIT_FAILURE;
    }

    if(reset) {
        unlink(eeprom);
        unlink(machine_state_file);
    }

    if(access(eeprom, F_OK)) {
        unlink(machine_state_file); // the tool table and the rack have to match
        printf("Setting up a new machine in %s\n", data);
        if(!fill_sd(sd_files, sd)) {
            fprintf(stderr, "The files for the SD card could not be copied from %s\n", sd_files);
            return EXIT_FAILURE;
        }
        // Under another name until it is complete, a setup that was interrupted is done again
        unlink(new_eeprom);
        if(!first_run(argv[0], new_eeprom, sd, setup, log) || rename(new_eeprom, eeprom)) {
            unlink(new_eeprom);
            fprintf(stderr, "The settings could not be written, see %s\n", log);
            return EXIT_FAILURE;
        }
    }

    printf("\n  %s\n\n  Machine:     http://localhost:%d/\n"
             "  FlexiSender: http://localhost:%d/sender/\n"
             "  WebSocket:   ws://localhost:%d\n\n", machine_model->name, port, port, port);
    fflush(stdout);

    static char *own[] = { "-n", "-b", "/dev/null", "-e", eeprom, "-d", sd };
    memcpy(&args[n], own, sizeof(own));
    n += sizeof(own) / sizeof(own[0]);
    args[n] = NULL;

    machine_enabled = true;
    signal(SIGINT, stop);
    signal(SIGHUP, stop);

    return __real_main(n, args);
}
