// writer.c
// Generates a mean-reverting continuous 2D random walk.

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <math.h> // Needed for Box-Muller transform

// The shared data structure
typedef struct {
    double x;
    double y;
} Point;

#define SHM_NAME "/gtk_pos_shm"
#define STEP_SIZE 0.05 // Controls the "jitter" or local randomness

// A factor slightly less than 1 to pull the spot back to the origin.
// A value closer to 1 results in a weaker pull and a wider wander.
#define RESTORING_FACTOR 0.999

// Function to generate two standard normal random variables (µ=0, σ=1)
void generate_gaussian_step(double *dx, double *dy) {
    double u1, u2;
    // Ensure u1 is not zero to avoid log(0)
    do {
        u1 = (double)rand() / RAND_MAX;
    } while (u1 == 0.0);
    u2 = (double)rand() / RAND_MAX;

    *dx = sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
    *dy = sqrt(-2.0 * log(u1)) * sin(2.0 * M_PI * u2);
}

int main() {
    int shm_fd = shm_open(SHM_NAME, O_CREAT | O_RDWR, 0666);
    if (shm_fd == -1) {
        perror("shm_open");
        return 1;
    }

    ftruncate(shm_fd, sizeof(Point));
    Point *shared_point = mmap(NULL, sizeof(Point), PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (shared_point == MAP_FAILED) {
        perror("mmap");
        return 1;
    }

    printf("Writer started. Generating a mean-reverting random walk. Press Ctrl+C to stop.\n");
    srand(time(NULL));

    // State variables to store the current position of the walk
    double current_x = 0.0;
    double current_y = 0.0;

    while (1) {
        double dx, dy;

        // 1. Generate a small random step
        generate_gaussian_step(&dx, &dy);
        dx *= STEP_SIZE;
        dy *= STEP_SIZE;

        // 2. Apply the restoring factor to pull the current position towards the origin
        current_x *= RESTORING_FACTOR;
        current_y *= RESTORING_FACTOR;

        // 3. Add the new random step
        current_x += dx;
        current_y += dy;

        // 4. Write the new position to shared memory
        shared_point->x = current_x;
        shared_point->y = current_y;

        usleep(1000); // 1 kHz update rate
    }

    // Cleanup (unreachable)
    munmap(shared_point, sizeof(Point));
    close(shm_fd);
    shm_unlink(SHM_NAME);

    return 0;
}

