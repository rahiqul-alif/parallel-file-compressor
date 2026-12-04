#include <windows.h>
#include <compressapi.h>
#include <cstdio>

DWORD WINAPI Worker(LPVOID param) {
    printf("Thread %d running, ID %lu\n", *(int*)param, GetCurrentThreadId());
    return 0;
}

int main() {
    HANDLE threads[4];
    int numbers[4] = {1, 2, 3, 4};

    for (int i = 0; i < 4; i++) {
        threads[i] = CreateThread(nullptr, 0, Worker, &numbers[i], 0, nullptr);
        if (!threads[i]) {
            printf("CreateThread failed: %lu\n", GetLastError());
            return 1;
        }
    }
    WaitForMultipleObjects(4, threads, TRUE, INFINITE);
    for (HANDLE t : threads) CloseHandle(t);

    COMPRESSOR_HANDLE compressor;
    if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &compressor)) {
        printf("Compression API failed: %lu\n", GetLastError());
        return 1;
    }
    CloseCompressor(compressor);

    printf("SETUP OK\n");
    return 0;
}
