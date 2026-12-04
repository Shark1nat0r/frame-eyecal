// Stand-in tracker: publishes records into eye-server.mmap the way Valve's tracker does, with the shim preloaded.
// Layout as in frame_eyecal_shim.c (OFF_S2C_MUTEX 0x08, OFF_S2C_COUNT 0x38, OFF_REC 0x157, REC_SIZE 0xebc, REC_*).
#define _GNU_SOURCE
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#define SIZE 324127
static uint8_t *b;
static void publish(const uint8_t *rec, int bump) {
    pthread_mutex_lock((pthread_mutex_t *)(b + 8));
    if (bump) { memcpy(b + 0x157, rec, 0xebc); ++*(uint32_t *)(b + 0x38); }
    pthread_mutex_unlock((pthread_mutex_t *)(b + 8));
}
static const int off[4] = {13, 25, 73, 61};
static void show(const char *tag) {
    printf("%s:", tag);
    for (int k = 0; k < 4; k++) {
        float g[3]; memcpy(g, b + 0x157 + off[k], 12);
        printf("  yaw %+.3f pitch %+.3f |g| %.5f", atan2f(g[0], -g[2]) * 57.29578f, atan2f(g[1], hypotf(g[0], g[2])) * 57.29578f,
               sqrtf(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]));
    }
    printf("\n");
}
int main(void) {
    int fd = shm_open("/eye-server.mmap", O_CREAT | O_RDWR, 0666);
    if (fd < 0 || ftruncate(fd, SIZE)) return 1;
    b = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    memset(b, 0, 0x2000); *(uint32_t *)b = 5;
    pthread_mutexattr_t a; pthread_mutexattr_init(&a); pthread_mutexattr_setpshared(&a, PTHREAD_PROCESS_SHARED);
    pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST);
    pthread_mutex_init((pthread_mutex_t *)(b + 8), &a);
    uint8_t rec[0xebc]; memset(rec, 0xAB, sizeof rec);
    float yaw = 10 / 57.29578f, pitch = -5 / 57.29578f;
    float g[3] = {sinf(yaw) * cosf(pitch), sinf(pitch), -cosf(yaw) * cosf(pitch)};
    for (int k = 0; k < 4; k++) { float q[3] = {g[0], g[1], g[2]}; if (off[k] == 61) for (int j = 0; j < 3; j++) q[j] *= 0.64f; memcpy(rec + off[k], q, 12); }
    for (int i = 0; i < 600; i++) publish(rec, 1);          // >= 256 unlocks triggers find_base()
    show("after publish     ");
    int other = 0;
    for (int i = 0; i < 0xebc; i++) { int in = 0; for (int k = 0; k < 4; k++) in |= i >= off[k] && i < off[k] + 12; if (!in && b[0x157 + i] != 0xAB) other++; }
    printf("bytes changed outside the gaze fields: %d\n", other);
    shm_unlink("/eye-server.mmap");
    return 0;
}
