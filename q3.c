#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CMD_SIZE           1024
#define MSG_SIZE           256
#define EXIT_CMD_NOT_FOUND 127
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

static void execute_simple_command(const char *cmd)
{
    pid_t pid = fork();

    if (pid == -1) {
        perror("fork");
        return;
    }
    /* Child: becomes the command; the parent goes on below */
    if (pid == 0) {
        execlp(cmd, cmd, (char *)NULL);
        perror(cmd);
        _exit(EXIT_CMD_NOT_FOUND);
    }
    if (waitpid(pid, NULL, 0) == -1) {
        perror("waitpid");
    }
}

/* sizeof counts the final '\0', so "exitx" is not accepted */
static int is_exit_command(const char *line)
{
    return strncmp(line, EXIT_CMD, sizeof(EXIT_CMD)) == 0;
}

int main(void)
{
    char line[CMD_SIZE];

    write_str(STDOUT_FILENO, WELCOME_MSG);
    while (1) {
        write_str(STDOUT_FILENO, PROMPT);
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
        if (line[0] == '\0') {
            continue;
        }
        if (is_exit_command(line)) {
            write_str(STDOUT_FILENO, BYE_MSG);
            break;
        }
        execute_simple_command(line);
    }
    return EXIT_SUCCESS;
}
