#ifndef NX_AUDIO_TEST_SWITCH_H
#define NX_AUDIO_TEST_SWITCH_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
typedef uint32_t u32;
typedef uint32_t Result;
#define R_SUCCEEDED(r) ((r) == 0)
#define R_FAILED(r) ((r) != 0)
typedef enum { AudioTarget_Invalid = 0, AudioTarget_Speaker = 1, AudioTarget_Headphone = 2,
               AudioTarget_Tv = 3, AudioTarget_UsbOutputDevice = 4, AudioTarget_Bluetooth = 5 } AudioTarget;
typedef struct AudioOutBuffer { struct AudioOutBuffer *next; void *buffer; uint64_t buffer_size, data_size, data_offset; } AudioOutBuffer;
Result audoutInitialize(void);
void audoutExit(void);
Result audctlInitialize(void);
void audctlExit(void);
Result audctlGetActiveOutputTarget(AudioTarget *);
Result audoutStartAudioOut(void);
Result audoutStopAudioOut(void);
Result audoutAppendAudioOutBuffer(AudioOutBuffer *);
Result audoutGetReleasedAudioOutBuffer(AudioOutBuffer **, u32 *);
void armDCacheFlush(void *, size_t);
typedef uint32_t Handle;
#define CUR_THREAD_HANDLE 0xFFFF8000
Result svcSetThreadPriority(Handle, u32);
void *memalign(size_t, size_t);
#endif
