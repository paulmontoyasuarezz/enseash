#include <string.h>
#include <unistd.h>

#define MSG_SIZE    256
#define WELCOME_MSG "Bienvenue dans le Shell ENSEA.\nPour quitter, tapez 'exit'.\n"
#define PROMPT      "enseash % "

/* Write a whole string with write(): printf is not allowed */
static void write_str(int fd, const char *msg)
{
    if (write(fd, msg, strnlen(msg, MSG_SIZE)) == -1) {
        /* Nothing to do if the terminal is gone */
    }
}

int main(void)
{
    write_str(STDOUT_FILENO, WELCOME_MSG);
    write_str(STDOUT_FILENO, PROMPT);
    return 0;
}
