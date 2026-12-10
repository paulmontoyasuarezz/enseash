CC      = gcc
CFLAGS  = -Wall -Wextra -std=gnu11 -g
QUESTIONS = q1 q2 q3 q4 q5 q6 q7 q8 q9

.PHONY: all clean

# "make" builds the final shell (question 9) and one binary per question
all: enseash $(QUESTIONS)

enseash: q9.c
	$(CC) $(CFLAGS) -o $@ $<

q%: q%.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f enseash $(QUESTIONS)
