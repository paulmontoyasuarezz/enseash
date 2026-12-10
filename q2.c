/*
 * enseash - Question 2
 * REPL: read a command, execute it (no arguments), go back to the prompt.
 */
#include <stdio.h>      /* perror only */
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CMD_SIZE           1024
#define MSG_SIZE           256
#define EXIT_CMD_NOT_FOUND 127   /* same convention as bash */
#define WELCOME_MSG "Bienvenue dans le Shell ENSEA.\nPour quitter, tapez 'exit'.\n"
#define PROMPT      "enseash % "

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

/* Fork, run the command in the child and wait for it in the parent */
static void execute_simple_command(const char *cmd)
{
    pid_t pid = fork();

    if (pid == -1) {
        perror("fork");
        return;
    }
    if (pid == 0) {
        execlp(cmd, cmd, (char *)NULL);
        perror(cmd);                    /* only reached if exec failed */
        _exit(EXIT_CMD_NOT_FOUND);
    }
    if (waitpid(pid, NULL, 0) == -1) {
        perror("waitpid");
    }
}

int main(void)
{
    char line[CMD_SIZE];

    write_str(STDOUT_FILENO, WELCOME_MSG);
    while (1) {
        write_str(STDOUT_FILENO, PROMPT);
        if (read_line(line, sizeof(line)) <= 0) {
            break;
        }
        if (line[0] == '\0') {
            continue;                   /* empty line: just show the prompt again */
        }
        execute_simple_command(line);
    }
    return EXIT_SUCCESS;
}
