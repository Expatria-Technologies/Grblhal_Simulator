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
      "    --web <port>       : start the machine, with a web server for the 3D view and a sender.\n"
      "    --data <folder>    : folder for the SD card, the settings and the state of the machine. default = machine\n"
      "    --reset            : start with a new machine: deletes the settings and restores the SD card.\n"
      "    --sender <folder>  : folder with flexisender.html, to test a working copy of FlexiSender.\n"
      "    --public           : accept connections from other computers.\n"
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
static bool fill_sd (const char *sd)
{
    char from[1024], to[1024];
    struct dirent *entry;
    bool ok = true;
    DIR *dir = opendir(MACHINE_SD_DIR);

    if(!dir)
        return false;
    while(ok && (entry = readdir(dir))) {
        if(*entry->d_name != '.') {
            snprintf(from, sizeof(from), "%s/%s", MACHINE_SD_DIR, entry->d_name);
            snprintf(to, sizeof(to), "%s/%s", sd, entry->d_name);
            ok = copy_file(from, to);
        }
    }
    closedir(dir);

    return ok;
}

// Number of lines answered with ok, -1 after an error
static int count_ok (const char *log)
{
    char line[256];
    int n = 0;
    FILE *file = fopen(log, "r");

    while(file && n >= 0 && fgets(line, sizeof(line), file)) {
        if(!strncmp(line, "ok", 2))
            n++;
        else if(!strncmp(line, "error:", 6) && n) // the first one is for the new EEPROM
            n = -1;
    }
    if(file)
        fclose(file);

    return n;
}

// The simulator stops when its input ends and it looks idle, which may be before
// the last settings are written. So the input is kept open until every line of
// setup.nc is answered.
static bool first_run (char *program, char *eeprom, char *sd, const char *log)
{
    char line[256];
    int status, input[2], lines = 0, answered = 0;
    FILE *setup = fopen(MACHINE_SETUP, "r");

    if(!setup)
        return false;
    if(pipe(input)) {
        fclose(setup);
        return false;
    }

    unlink(log);
    fflush(stdout);
    pid_t pid = fork();

    if(pid == 0) {
        char *args[] = { program, "-n", "-t", "0", "-b", "/dev/null", "-e", eeprom, "-d", sd, NULL };
        close(input[1]);
        if(dup2(input[0], STDIN_FILENO) < 0 || !freopen(log, "w", stdout))
            _exit(1);
        close(input[0]);
        setvbuf(stdout, NULL, _IOLBF, BUFSIZ);
        alarm(60);
        exit(__real_main(10, args));
    }

    close(input[0]);
    // The file is far smaller than the buffer of a pipe, this does not block
    while(pid > 0 && fgets(line, sizeof(line), setup)) {
        if(write(input[1], line, strlen(line)) < 0)
            break;
        lines++;
    }
    fclose(setup);

    bool running = pid > 0;
    while(running && (answered = count_ok(log)) >= 0 && answered < lines) {
        usleep(20000);
        running = waitpid(pid, &status, WNOHANG) == 0;
    }
    close(input[1]);
    if(running && waitpid(pid, &status, 0) != pid)
        return false;

    return pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0 && lines && count_ok(log) == lines;
}

static void stop (int signum)
{
    machine_save();
    eeprom_close();
    _exit(signum == SIGINT ? 0 : 128 + signum);
}

int __wrap_main (int argc, char *argv[])
{
    char *args[64], *data = "machine";
    static char sd[600], eeprom[600], new_eeprom[600], log[600];
    web_options_t web = { .web = MACHINE_WEB_DIR, .sender = MACHINE_SENDER_DIR };
    int n = 0, port = 0;
    bool reset = false;

    args[n++] = argv[0];
    for(int i = 1; i < argc && n < 50; i++) {
        bool more = i + 1 < argc;
        if(!strcmp(argv[i], "--web") && more)
            port = atoi(argv[++i]);
        else if(!strcmp(argv[i], "--data") && more)
            data = argv[++i];
        else if(!strcmp(argv[i], "--sender") && more)
            web.sender = argv[++i];
        else if(!strcmp(argv[i], "--reset"))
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
        if(!fill_sd(sd)) {
            fprintf(stderr, "The files for the SD card could not be copied from %s\n", MACHINE_SD_DIR);
            return EXIT_FAILURE;
        }
        // Under another name until it is complete, a setup that was interrupted is done again
        unlink(new_eeprom);
        if(!first_run(argv[0], new_eeprom, sd, log) || rename(new_eeprom, eeprom)) {
            unlink(new_eeprom);
            fprintf(stderr, "The settings could not be written, see %s\n", log);
            return EXIT_FAILURE;
        }
    }

    printf("\n  Machine:     http://localhost:%d/\n"
             "  FlexiSender: http://localhost:%d/sender/\n"
             "  WebSocket:   ws://localhost:%d\n\n", port, port, port);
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
