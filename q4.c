/*
 * enseash - Question 4
 * The prompt shows the exit code (or the signal) of the previous command.
 */
#include <stdio.h>      /* perror and snprintf only, never printf */
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CMD_SIZE           1024
#define PROMPT_SIZE        64
#define MSG_SIZE           256
#define EXIT_CMD_NOT_FOUND 127   /* same convention as bash */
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

/*
 * Fork, run the command in the child and wait for it in the parent.
 * Returns 1 and fills *status when the command was run, 0 otherwise.
 */
static int execute_simple_command(const char *cmd, int *status)
{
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
    return 1;
}

/* Build the prompt: plain before the first command, then with exit code or signal */
static void build_prompt(char *prompt, size_t size, int has_status, int status)
{
    if (!has_status) {
        snprintf(prompt, size, "%s", PROMPT);
    } else if (WIFEXITED(status)) {
        snprintf(prompt, size, "enseash [exit:%d] %% ", WEXITSTATUS(status));
    } else if (WIFSIGNALED(status)) {
        snprintf(prompt, size, "enseash [sign:%d] %% ", WTERMSIG(status));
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

    write_str(STDOUT_FILENO, WELCOME_MSG);
    while (1) {
        build_prompt(prompt, sizeof(prompt), has_status, status);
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
        has_status = execute_simple_command(line, &status);
    }
    return EXIT_SUCCESS;
}
