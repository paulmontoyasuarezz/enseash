/*
 * enseash - Question 5
 * The prompt also shows the execution time measured with clock_gettime.
 */
#include <stdio.h>      /* perror and snprintf only, never printf */
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CMD_SIZE           1024
#define PROMPT_SIZE        64
#define MSG_SIZE           256
#define EXIT_CMD_NOT_FOUND 127   /* same convention as bash */
#define MS_PER_S           1000L
#define NS_PER_MS          1000000L
#define WELCOME_MSG "Bienvenue dans le Shell ENSEA.\nPour quitter, tapez 'exit'.\n"
#define PROMPT      "enseash % "
#define EXIT_CMD    "exit"
#define BYE_MSG     "Bye bye...\n"

/* Write a null-terminated string to the given file descriptor */
static void write_str(int fd, const char *msg)
{
    if (write(fd, msg, strnlen(msg, MSG_SIZE)) == -1) {
        /* Nothing sensible can be done if the terminal is gone */
    }
}

/*
 * Read one line from stdin, byte by byte so that it also works when
 * several lines arrive at once (pipe, here-document).
 * The trailing newline is removed.
 * Returns the number of bytes consumed, 0 on end of file, -1 on error.
 */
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
    return (ssize_t)len;   /* 0 when Ctrl+D is pressed on an empty line */
}

/* Elapsed time between two instants, in milliseconds */
static long elapsed_ms(const struct timespec *start, const struct timespec *end)
{
    return (end->tv_sec - start->tv_sec) * MS_PER_S
         + (end->tv_nsec - start->tv_nsec) / NS_PER_MS;
}

/*
 * Fork, run the command in the child and wait for it in the parent.
 * Returns 1 and fills *status and *duration_ms when the command was run,
 * 0 otherwise.
 */
static int execute_simple_command(const char *cmd, int *status, long *duration_ms)
{
    struct timespec start, end;

    clock_gettime(CLOCK_MONOTONIC, &start);
    pid_t pid = fork();

    if (pid == -1) {
        perror("fork");
        return 0;
    }
    if (pid == 0) {
        execlp(cmd, cmd, (char *)NULL);
        perror(cmd);                    /* only reached if exec failed */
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

/* Build the prompt: plain before the first command, then with status and duration */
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

/* Return 1 if the line is exactly the "exit" command */
static int is_exit_command(const char *line)
{
    return strncmp(line, EXIT_CMD, sizeof(EXIT_CMD)) == 0;
}

int main(void)
{
    char line[CMD_SIZE];
    char prompt[PROMPT_SIZE];
    int has_status = 0;
    int status = 0;
    long duration_ms = 0;

    write_str(STDOUT_FILENO, WELCOME_MSG);
    while (1) {
        build_prompt(prompt, sizeof(prompt), has_status, status, duration_ms);
        write_str(STDOUT_FILENO, prompt);
        ssize_t n = read_line(line, sizeof(line));

        if (n == 0) {                   /* Ctrl+D */
            write_str(STDOUT_FILENO, "\n" BYE_MSG);
            break;
        }
        if (n < 0) {
            perror("read");
            break;
        }
        if (line[0] == '\0') {
            continue;                   /* empty line: just show the prompt again */
        }
        if (is_exit_command(line)) {
            write_str(STDOUT_FILENO, BYE_MSG);
            break;
        }
        has_status = execute_simple_command(line, &status, &duration_ms);
    }
    return EXIT_SUCCESS;
}
