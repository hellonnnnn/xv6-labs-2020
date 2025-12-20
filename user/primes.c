#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

void sieve(int read_fd[2])
{
    int p = 0;
    read(read_fd[0], &p, sizeof(int));
    if (p == -1) {
        exit(0);
    }
    printf("prime %d\n", p);

    int filter_pipe[2];
    pipe(filter_pipe);

    if (fork() == 0)
    {
        close(read_fd[0]);
        close(filter_pipe[1]);
        sieve(filter_pipe);
        exit(0);
    }
    else
    {
        close(filter_pipe[0]);
        int n;
        while (read(read_fd[0], &n, sizeof(int)) > 0 && n != -1)
        {
            if (n % p != 0)
            {
                write(filter_pipe[1], &n, sizeof(int));
            }
        }

        n = -1;
        write(filter_pipe[1], &n, sizeof(int));
        wait(0);
        exit(0);
    }
}

int main(int argc, char **argv)
{
    int input_pipe[2];
    pipe(input_pipe);

    if (fork() == 0)
    {
        close(input_pipe[1]);
        sieve(input_pipe);
        exit(0);
    }
    else{
        close(input_pipe[0]);
        for (int i = 2; i <= 35; i++)
        {
            write(input_pipe[1], &i, sizeof(int));
        }
        int end_signal = -1;
        write(input_pipe[1], &end_signal, sizeof(int));
    }
    wait(0);
    exit(0);
}