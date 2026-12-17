#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CMD_SIZE           1024
#define PROMPT_SIZE        64
#define MAX_ARGS           64
#define ARG_DELIMITERS     " \t"
#define MSG_SIZE           256
#define EXIT_CMD_NOT_FOUND 127
#define MS_PER_S           1000L
#define NS_PER_MS          1000000L
#define WELCOME_MSG "Bienvenue dans le Shell ENSEA.\nPour quitter, tapez 'exit'.\n"
#define PROMPT      "enseash % "
#define EXIT_CMD    "exit"
#define BYE_MSG     "Bye bye...\n"

/* Write a whole string with write(): printf is not allowed */
static void write_str(int fd, const char *msg)
{
    if (write(fd, msg, strnlen(msg, MSG_SIZE)) == -1) {
        /* Nothing to do if the terminal is gone */
    }
}

/* Read one line byte by byte; returns 0 on Ctrl+D (end of file) */
static ssize_t read_line(char *line, size_t size)
{
    size_t len = 0;
    char c;
    ssize_t n;

    while ((n = read(STDIN_FILENO, &c, 1)) == 1) {
        if (c == '\n') {
            line[len] = '\0';
            return (ssize_t)len + 1;
        }
        if (len < size - 1) {
            line[len++] = c;
        }
    }
    line[len] = '\0';
    if (n == -1) {
        return -1;
    }
    return (ssize_t)len;
}

/* Difference between two timespec values, in milliseconds */
static long elapsed_ms(const struct timespec *start, const struct timespec *end)
{
    return (end->tv_sec - start->tv_sec) * MS_PER_S
         + (end->tv_nsec - start->tv_nsec) / NS_PER_MS;
}

/* Split the line on blanks; argv must end with NULL for execvp */
static int parse_arguments(char *line, char *argv[], int max_args)
{
    int argc = 0;
    char *saveptr = NULL;
    char *token = strtok_r(line, ARG_DELIMITERS, &saveptr);

    while (token != NULL && argc < max_args - 1) {
        argv[argc++] = token;
        token = strtok_r(NULL, ARG_DELIMITERS, &saveptr);
    }
    argv[argc] = NULL;
    return argc;
}

static int execute_command(char *const argv[], int *status, long *duration_ms)
{
    struct timespec start, end;

    /* Monotonic clock: not affected by changes of the system time */
    clock_gettime(CLOCK_MONOTONIC, &start);
    pid_t pid = fork();

    if (pid == -1) {
        perror("fork");
        return 0;
    }
    /* Child: becomes the command; the parent goes on below */
    if (pid == 0) {
        execvp(argv[0], argv);
        perror(argv[0]);
        _exit(EXIT_CMD_NOT_FOUND);
    }
    if (waitpid(pid, status, 0) == -1) {
        perror("waitpid");
        return 0;
    }
    clock_gettime(CLOCK_MONOTONIC, &end);
    *duration_ms = elapsed_ms(&start, &end);
    return 1;
}

/* Prompt shows the exit code or the signal of the last command */
static void build_prompt(char *prompt, size_t size, int has_status, int status,
                         long duration_ms)
{
    if (!has_status) {
        snprintf(prompt, size, "%s", PROMPT);
    } else if (WIFEXITED(status)) {
        snprintf(prompt, size, "enseash [exit:%d|%ldms] %% ",
                 WEXITSTATUS(status), duration_ms);
    } else if (WIFSIGNALED(status)) {
        snprintf(prompt, size, "enseash [sign:%d|%ldms] %% ",
                 WTERMSIG(status), duration_ms);
    } else {
        snprintf(prompt, size, "%s", PROMPT);
    }
}

/* sizeof counts the final '\0', so "exitx" is not accepted */
static int is_exit_command(const char *name)
{
    return strncmp(name, EXIT_CMD, sizeof(EXIT_CMD)) == 0;
}

int main(void)
{
    char line[CMD_SIZE];
    char *argv[MAX_ARGS];
    char prompt[PROMPT_SIZE];
    int has_status = 0;
    int status = 0;
    long duration_ms = 0;

    write_str(STDOUT_FILENO, WELCOME_MSG);
    while (1) {
        build_prompt(prompt, sizeof(prompt), has_status, status, duration_ms);
        write_str(STDOUT_FILENO, prompt);
        ssize_t n = read_line(line, sizeof(line));

        /* read_line returns 0 on Ctrl+D */
        if (n == 0) {
            write_str(STDOUT_FILENO, "\n" BYE_MSG);
            break;
        }
        if (n < 0) {
            perror("read");
            break;
        }
        if (parse_arguments(line, argv, MAX_ARGS) == 0) {
            continue;
        }
        if (is_exit_command(argv[0])) {
            write_str(STDOUT_FILENO, BYE_MSG);
            break;
        }
        has_status = execute_command(argv, &status, &duration_ms);
    }
    return EXIT_SUCCESS;
}
