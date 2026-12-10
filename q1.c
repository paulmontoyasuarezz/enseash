/*
 * enseash - Question 1
 * Display a welcome message followed by a simple prompt.
 */
#include <string.h>
#include <unistd.h>

#define MSG_SIZE    256
#define WELCOME_MSG "Bienvenue dans le Shell ENSEA.\nPour quitter, tapez 'exit'.\n"
#define PROMPT      "enseash % "

/* Write a null-terminated string to the given file descriptor */
static void write_str(int fd, const char *msg)
{
    if (write(fd, msg, strnlen(msg, MSG_SIZE)) == -1) {
        /* Nothing sensible can be done if the terminal is gone */
    }
}

int main(void)
{
    write_str(STDOUT_FILENO, WELCOME_MSG);
    write_str(STDOUT_FILENO, PROMPT);
    return 0;
}
