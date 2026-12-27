# OHOS / HarmonyOS native AVCodec audio-decode C API — exact shapes

**SDK audited:** `C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony`
(`ets/oh-uni-package.json` → `"apiVersion": "26"`, `"platformVersion": "26.0.0"`, `version 26.0.0.105`)

**Headers read (all exist):**
`native\sysroot\usr\include\multimedia\player_framework\`
`native_avsource.h`, `native_avdemuxer.h`, `native_avcodec_audiodecoder.h`,
`native_avcodec_audiocodec.h`, `native_avcodec_base.h`, `native_avformat.h`,
`native_avbuffer.h`, `native_avbuffer_info.h`, `native_avmemory.h`,
`native_averrors.h`, `avmedia_base.h`, `media_types.h`,
`avcodec_audio_channel_layout.h`, and `multimedia\native_audio_channel_layout.h`.

**Stub libraries read with symbol extraction** (`sysroot\usr\lib\{aarch64-linux-ohos,arm-linux-ohos,x86_64-linux-ohos}\`).

Absolute root used everywhere below:
`C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony\native\sysroot\usr\include\multimedia\player_framework\`

All C declarations below are copied **verbatim** from the headers (the `__attribute__((__availability__(ohos, introduced=X)))` suffixes are reproduced where they are part of the declaration; they are harmless in C++).

---

## 0. Two API families — read this first

There are **two** audio-decoder API families in this SDK:

| Family | Header | Library | Status |
|---|---|---|---|
| `OH_AudioDecoder_*` | `native_avcodec_audiodecoder.h` | `libnative_media_adec.so` | **Deprecated since API 11** (whole header, all 15 symbols) |
| `OH_AudioCodec_*` | `native_avcodec_audiocodec.h` | `libnative_media_acodec.so` | **Current / recommended** (since API 11, sync mode added API 20) |

Both are still exported for ABI compatibility (verified in the stubs). **For a new integration use `OH_AudioCodec_*` with `OH_AVCodecCallback`.**

---

## 1. OH_AVSource — creating a source from a file path

There is **NO path-based constructor.** There is no `OH_AVSource_CreateWithPath` / `...CreateWithFile` anywhere in the header or in the stub exports (exported symbols are exactly: `OH_AVSource_CreateWithDataSource`, `OH_AVSource_CreateWithDataSourceExt`, `OH_AVSource_CreateWithFD`, `OH_AVSource_CreateWithURI`, `OH_AVSource_Destroy`, `OH_AVSource_GetCustomMetadataFormat`, `OH_AVSource_GetSourceFormat`, `OH_AVSource_GetTrackFormat`).

For a **file path** you must `open()` it yourself and pass the **file descriptor** plus `offset`/`size`:

```c
typedef struct OH_AVSource OH_AVSource;

OH_AVSource *OH_AVSource_CreateWithFD(int32_t fd, int64_t offset, int64_t size)
__attribute__((__availability__(ohos, introduced=10.0.0)));

OH_AVSource *OH_AVSource_CreateWithURI(char *uri) __attribute__((__availability__(ohos, introduced=10.0.0)));

OH_AVSource *OH_AVSource_CreateWithDataSource(OH_AVDataSource *dataSource)
__attribute__((__availability__(ohos, introduced=12.0.0)));

OH_AVSource *OH_AVSource_CreateWithDataSourceExt(OH_AVDataSourceExt *dataSource, void *userData)
__attribute__((__availability__(ohos, introduced=20.0.0)));

OH_AVErrCode OH_AVSource_Destroy(OH_AVSource *source) __attribute__((__availability__(ohos, introduced=10.0.0)));

OH_AVFormat *OH_AVSource_GetSourceFormat(OH_AVSource *source) __attribute__((__availability__(ohos, introduced=10.0.0)));

OH_AVFormat *OH_AVSource_GetTrackFormat(OH_AVSource *source, uint32_t trackIndex)
__attribute__((__availability__(ohos, introduced=10.0.0)));

OH_AVFormat *OH_AVSource_GetCustomMetadataFormat(OH_AVSource *source)
__attribute__((__availability__(ohos, introduced=18.0.0)));
```

`offset` must be the start of the file and `size` must be the real file size, otherwise "undefined errors such as creation failure and demultiplexing failure may occur" (header words). Canonical usage (this is what the official OHOS demuxer guide does):

```cpp
#include <fcntl.h>
#include <sys/stat.h>
int32_t fd = open(path.c_str(), O_RDONLY);
struct stat st{};
int64_t fileSize = (stat(path.c_str(), &st) == 0) ? (int64_t)st.st_size : 0;
OH_AVSource *source = OH_AVSource_CreateWithFD(fd, 0, fileSize);   // NULL on failure
...
OH_AVSource_Destroy(source); source = nullptr; close(fd);
```

`OH_AVSource_GetSourceFormat` / `OH_AVSource_GetTrackFormat` return an `OH_AVFormat*` that **you must release with `OH_AVFormat_Destroy`**.

The user-data-source structs (from `native_avcodec_base.h`):

```c
typedef int32_t (*OH_AVDataSourceReadAt)(OH_AVBuffer *data, int32_t length, int64_t pos);

typedef struct OH_AVDataSource {
    int64_t size;
    OH_AVDataSourceReadAt readAt;
} OH_AVDataSource;

typedef int32_t (*OH_AVDataSourceReadAtExt)(OH_AVBuffer *data, int32_t length, int64_t pos, void *userData);

typedef struct OH_AVDataSourceExt {
    int64_t size;
    OH_AVDataSourceReadAtExt readAt;
} OH_AVDataSourceExt;
```

---

## 2. OH_AVDemuxer

```c
typedef struct OH_AVDemuxer OH_AVDemuxer;

OH_AVDemuxer *OH_AVDemuxer_CreateWithSource(OH_AVSource *source)
__attribute__((__availability__(ohos, introduced=10.0.0)));

OH_AVErrCode OH_AVDemuxer_Destroy(OH_AVDemuxer *demuxer) __attribute__((__availability__(ohos, introduced=10.0.0)));

OH_AVErrCode OH_AVDemuxer_SelectTrackByID(OH_AVDemuxer *demuxer, uint32_t trackIndex)
__attribute__((__availability__(ohos, introduced=10.0.0)));

OH_AVErrCode OH_AVDemuxer_UnselectTrackByID(OH_AVDemuxer *demuxer, uint32_t trackIndex)
__attribute__((__availability__(ohos, introduced=10.0.0)));

/* DEPRECATED since 11 — takes OH_AVMemory + OH_AVCodecBufferAttr */
OH_AVErrCode OH_AVDemuxer_ReadSample(OH_AVDemuxer *demuxer, uint32_t trackIndex,
    OH_AVMemory *sample, OH_AVCodecBufferAttr *info)
    __attribute__((__availability__(ohos, introduced=10.0.0)));

/* RECOMMENDED since 11 */
OH_AVErrCode OH_AVDemuxer_ReadSampleBuffer(OH_AVDemuxer *demuxer, uint32_t trackIndex,
    OH_AVBuffer *sample)
    __attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AVDemuxer_SeekToTime(OH_AVDemuxer *demuxer, int64_t millisecond, OH_AVSeekMode mode)
__attribute__((__availability__(ohos, introduced=10.0.0)));

OH_AVErrCode OH_AVDemuxer_SetMediaKeySystemInfoCallback(OH_AVDemuxer *demuxer,
    DRM_MediaKeySystemInfoCallback callback)
    __attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AVDemuxer_SetDemuxerMediaKeySystemInfoCallback(OH_AVDemuxer *demuxer,
    Demuxer_MediaKeySystemInfoCallback callback)
    __attribute__((__availability__(ohos, introduced=12.0.0)));

OH_AVErrCode OH_AVDemuxer_GetMediaKeySystemInfo(OH_AVDemuxer *demuxer, DRM_MediaKeySystemInfo *mediaKeySystemInfo)
__attribute__((__availability__(ohos, introduced=11.0.0)));
```

Track indices are `uint32_t`. `ReadSampleBuffer` reads into the `OH_AVBuffer` you pass (typically the decoder's own input buffer obtained from `OH_AVCodecOnNeedInputBuffer`) and fills its attrs (`pts`, `size`, `offset`, `flags`). Return values: `AV_ERR_OK`; `AV_ERR_INVALID_VAL`; `AV_ERR_OPERATE_NOT_PERMIT` (track not selected / demuxer not initialised); `AV_ERR_NO_MEMORY` (capacity too small); `AV_ERR_UNKNOWN` (failed to read/parse the frame — this is also what end-of-file surfaces as).

Seek mode enum (from `native_avcodec_base.h`):

```c
typedef enum OH_AVSeekMode {
    SEEK_MODE_NEXT_SYNC = 0,
    SEEK_MODE_PREVIOUS_SYNC,      /* == 1 */
    SEEK_MODE_CLOSEST_SYNC        /* == 2 */
} OH_AVSeekMode;
```

> Note: `avmedia_base.h` defines a **different**, unrelated enum `OH_AVMedia_SeekMode { OH_AVMEDIA_SEEK_NEXT_SYNC = 0, OH_AVMEDIA_SEEK_PREVIOUS_SYNC = 1, OH_AVMEDIA_SEEK_CLOSEST_SYNC = 2, OH_AVMEDIA_SEEK_CLOSEST = 3 }` living in `libavmedia_base.so` (MediaKit). **Do not pass that to `OH_AVDemuxer_SeekToTime`.**

### Track discovery (exact recipe)

1. `OH_AVFormat *srcFmt = OH_AVSource_GetSourceFormat(source);`
2. `OH_AVFormat_GetIntValue(srcFmt, OH_MD_KEY_TRACK_COUNT, &trackCount);` — `OH_MD_KEY_TRACK_COUNT` is `int32_t`.
3. `OH_AVFormat_Destroy(srcFmt);`
4. For `uint32_t i = 0; i < (uint32_t)trackCount; ++i`:
   `OH_AVFormat *tf = OH_AVSource_GetTrackFormat(source, i);`
   `OH_AVFormat_GetIntValue(tf, OH_MD_KEY_TRACK_TYPE, &trackType);`  ← **`OH_MD_KEY_TRACK_TYPE` is an `int32_t`, NOT a string.**
   `OH_AVFormat_GetStringValue(tf, OH_MD_KEY_CODEC_MIME, &mime);`    ← **this is the MIME key, `char *`.**
   `OH_AVFormat_GetIntValue(tf, OH_MD_KEY_AUD_SAMPLE_RATE, &sr);`
   `OH_AVFormat_GetIntValue(tf, OH_MD_KEY_AUD_CHANNEL_COUNT, &ch);`
   `OH_AVFormat_GetIntValue(tf, OH_MD_KEY_AUDIO_SAMPLE_FORMAT, &fmt);`
   then `OH_AVFormat_Destroy(tf);` when done (or keep one and `OH_AVFormat_Copy` before Configure).

Track-type enum (`OH_MD_KEY_TRACK_TYPE` values, from `native_avcodec_base.h`):

```c
typedef enum OH_MediaType {
    MEDIA_TYPE_AUD = 0,
    MEDIA_TYPE_VID = 1,
    MEDIA_TYPE_SUBTITLE = 2,
    MEDIA_TYPE_TIMED_METADATA = 5,
    MEDIA_TYPE_AUXILIARY = 6
} OH_MediaType;
```

Possible **audio** values of `OH_MD_KEY_CODEC_MIME` (all of these are declared `extern const char *` in `native_avcodec_base.h`; values verified from upstream OpenHarmony source, see §9): `"audio/mp4a-latm"`, `"audio/mpeg"`, `"audio/flac"`, `"audio/vorbis"`, `"audio/opus"`, `"audio/raw"`, `"audio/g711mu"`, `"audio/g711a"`, `"audio/3gpp"`, `"audio/amr-wb"`, `"audio/x-ape"`, `"audio/alac"`, `"audio/ac3"`, `"audio/eac3"`, `"audio/wmav1"`, `"audio/wmav2"`, `"audio/wmapro"`, `"audio/gsm"`, `"audio/gsm_ms"`, `"audio/twinvq"`, `"audio/ilbc"`, `"audio/truehd"`, `"audio/dvaudio"`, `"audio/dts"`, `"audio/cook"`, `"audio/av3a"` (Audio Vivid).

---

## 3. The decoder

### 3a. `OH_AudioDecoder_*` (deprecated since API 11) — `libnative_media_adec.so`

```c
OH_AVCodec *OH_AudioDecoder_CreateByMime(const char *mime) __attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVCodec *OH_AudioDecoder_CreateByName(const char *name) __attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVErrCode OH_AudioDecoder_Destroy(OH_AVCodec *codec) __attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVErrCode OH_AudioDecoder_SetCallback(OH_AVCodec *codec, OH_AVCodecAsyncCallback callback, void *userData)
__attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVErrCode OH_AudioDecoder_Configure(OH_AVCodec *codec, OH_AVFormat *format)
__attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVErrCode OH_AudioDecoder_Prepare(OH_AVCodec *codec) __attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVErrCode OH_AudioDecoder_Start(OH_AVCodec *codec) __attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVErrCode OH_AudioDecoder_Stop(OH_AVCodec *codec) __attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVErrCode OH_AudioDecoder_Flush(OH_AVCodec *codec) __attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVErrCode OH_AudioDecoder_Reset(OH_AVCodec *codec) __attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVFormat *OH_AudioDecoder_GetOutputDescription(OH_AVCodec *codec)
__attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVErrCode OH_AudioDecoder_SetParameter(OH_AVCodec *codec, OH_AVFormat *format)
__attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVErrCode OH_AudioDecoder_PushInputData(OH_AVCodec *codec, uint32_t index, OH_AVCodecBufferAttr attr)
__attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVErrCode OH_AudioDecoder_FreeOutputData(OH_AVCodec *codec, uint32_t index)
__attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVErrCode OH_AudioDecoder_IsValid(OH_AVCodec *codec, bool *isValid)
__attribute__((__availability__(ohos, introduced=10.0.0)));
```

**There is no `OH_AudioDecoder_RegisterCallback`** — `SetCallback` (with the deprecated `OH_AVCodecAsyncCallback`) is the only callback registration for this family. Note `Configure` takes a **non-const** `OH_AVFormat *`, and `PushInputData` takes the `OH_AVCodecBufferAttr` **by value**.

### 3b. `OH_AudioCodec_*` (recommended) — `libnative_media_acodec.so`

```c
OH_AVCodec *OH_AudioCodec_CreateByMime(const char *mime, bool isEncoder)
__attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVCodec *OH_AudioCodec_CreateByName(const char *name) __attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AudioCodec_Destroy(OH_AVCodec *codec) __attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AudioCodec_RegisterCallback(OH_AVCodec *codec, OH_AVCodecCallback callback, void *userData)
__attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AudioCodec_Configure(OH_AVCodec *codec, const OH_AVFormat *format)
__attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AudioCodec_Prepare(OH_AVCodec *codec) __attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AudioCodec_Start(OH_AVCodec *codec) __attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AudioCodec_Stop(OH_AVCodec *codec) __attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AudioCodec_Flush(OH_AVCodec *codec) __attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AudioCodec_Reset(OH_AVCodec *codec) __attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVFormat *OH_AudioCodec_GetOutputDescription(OH_AVCodec *codec)
__attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AudioCodec_SetParameter(OH_AVCodec *codec, const OH_AVFormat *format)
__attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AudioCodec_PushInputBuffer(OH_AVCodec *codec, uint32_t index)
__attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AudioCodec_FreeOutputBuffer(OH_AVCodec *codec, uint32_t index)
__attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AudioCodec_IsValid(OH_AVCodec *codec, bool *isValid)
__attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AudioCodec_SetDecryptionConfig(OH_AVCodec *codec, MediaKeySession *mediaKeySession,
    bool secureAudio)
    __attribute__((__availability__(ohos, introduced=12.0.0)));

/* Synchronous mode only (API 20+). Enable with OH_MD_KEY_ENABLE_SYNC_MODE = 1 at Configure time. */
OH_AVErrCode OH_AudioCodec_QueryInputBuffer(struct OH_AVCodec *codec, uint32_t *index, int64_t timeoutUs)
__attribute__((__availability__(ohos, introduced=20.0.0)));

OH_AVBuffer *OH_AudioCodec_GetInputBuffer(struct OH_AVCodec *codec, uint32_t index)
__attribute__((__availability__(ohos, introduced=20.0.0)));

OH_AVErrCode OH_AudioCodec_QueryOutputBuffer(struct OH_AVCodec *codec, uint32_t *index, int64_t timeoutUs)
__attribute__((__availability__(ohos, introduced=20.0.0)));

OH_AVBuffer *OH_AudioCodec_GetOutputBuffer(struct OH_AVCodec *codec, uint32_t index)
__attribute__((__availability__(ohos, introduced=20.0.0)));
```

`isEncoder == false` creates a **decoder**. `PushInputBuffer` takes only the index — the attributes are set on the `OH_AVBuffer` itself beforehand.

### 3c. `OH_AVCodecAsyncCallback` — EXACT definition (deprecated since 11)

```c
typedef void (*OH_AVCodecOnError)(OH_AVCodec *codec, int32_t errorCode, void *userData);

typedef void (*OH_AVCodecOnStreamChanged)(OH_AVCodec *codec, OH_AVFormat *format, void *userData);

typedef void (*OH_AVCodecOnNeedInputData)(OH_AVCodec *codec, uint32_t index, OH_AVMemory *data, void *userData);

typedef void (*OH_AVCodecOnNewOutputData)(OH_AVCodec *codec, uint32_t index, OH_AVMemory *data,
                                          OH_AVCodecBufferAttr *attr, void *userData);

typedef struct OH_AVCodecAsyncCallback {
    OH_AVCodecOnError onError;
    OH_AVCodecOnStreamChanged onStreamChanged;
    OH_AVCodecOnNeedInputData onNeedInputData;
    OH_AVCodecOnNewOutputData onNeedOutputData;
} OH_AVCodecAsyncCallback;
```

Member order is exactly `onError`, `onStreamChanged`, `onNeedInputData`, `onNeedOutputData` (both `onNeedInputData` and `onNeedOutputData` are marked `@deprecated since 11`).

### 3d. Newer non-deprecated callbacks — EXACT definition (recommended)

```c
typedef void (*OH_AVCodecOnNeedInputBuffer)(OH_AVCodec *codec, uint32_t index, OH_AVBuffer *buffer, void *userData);

typedef void (*OH_AVCodecOnNewOutputBuffer)(OH_AVCodec *codec, uint32_t index, OH_AVBuffer *buffer, void *userData);

typedef struct OH_AVCodecCallback {
    OH_AVCodecOnError onError;
    OH_AVCodecOnStreamChanged onStreamChanged;
    OH_AVCodecOnNeedInputBuffer onNeedInputBuffer;
    OH_AVCodecOnNewOutputBuffer onNewOutputBuffer;
} OH_AVCodecCallback;
```

(the reusable `OH_AVCodecOnError` / `OH_AVCodecOnStreamChanged` typedefs are shared by both structs).

**Recommendation for a new integration:** `OH_AudioCodec_*` (`libnative_media_acodec.so`) + `OH_AudioCodec_RegisterCallback(codec, OH_AVCodecCallback{...}, userData)`.
Rationale: `OH_AudioDecoder_*`/`OH_AVCodecAsyncCallback` are deprecated since API 11, the deprecated output callback carries a raw `OH_AVMemory*` plus a short-lived `OH_AVCodecBufferAttr*`, whereas the new callback hands you the `OH_AVBuffer*` whose lifetime you control and whose attrs you read with `OH_AVBuffer_GetBufferAttr`.
If you prefer a straight-line loop (no callback threading), API 20+ synchronous mode is available: set `OH_MD_KEY_ENABLE_SYNC_MODE` (int32, 1) in the configure format and use `QueryInputBuffer`/`GetInputBuffer`/`PushInputBuffer`/`QueryOutputBuffer`/`GetOutputBuffer`/`FreeOutputBuffer`. In sync mode `AV_ERR_TRY_AGAIN_LATER` (5410006) means "wait and retry" and `AV_ERR_STREAM_CHANGED` (5410005) means "re-read `OH_AudioCodec_GetOutputDescription`".

### 3e. `OH_AVCodecBufferAttr` and `OH_AVCodecBufferFlags` — EXACT (from `native_avbuffer_info.h`)

```c
typedef enum OH_AVCodecBufferFlags {
    AVCODEC_BUFFER_FLAGS_NONE = 0,
    AVCODEC_BUFFER_FLAGS_EOS = 1 << 0,                 /* == 1  */
    AVCODEC_BUFFER_FLAGS_SYNC_FRAME = 1 << 1,          /* == 2  */
    AVCODEC_BUFFER_FLAGS_INCOMPLETE_FRAME = 1 << 2,    /* == 4  */
    AVCODEC_BUFFER_FLAGS_CODEC_DATA = 1 << 3,          /* == 8  */
    AVCODEC_BUFFER_FLAGS_DISCARD = 1 << 4,             /* == 16 */
    AVCODEC_BUFFER_FLAGS_DISPOSABLE = 1 << 5           /* == 32 */
} OH_AVCodecBufferFlags;

typedef struct OH_AVCodecBufferAttr {
    int64_t pts;      /* microseconds */
    int32_t size;     /* bytes of valid data */
    int32_t offset;   /* offset of valid data inside the buffer */
    uint32_t flags;   /* OH_AVCodecBufferFlags */
} OH_AVCodecBufferAttr;
```

---

## 4. Buffer access

### OH_AVBuffer (`libnative_media_core.so`) — use this

```c
typedef struct OH_AVBuffer OH_AVBuffer;

OH_AVBuffer *OH_AVBuffer_Create(int32_t capacity) __attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AVBuffer_Destroy(OH_AVBuffer *buffer) __attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AVBuffer_GetBufferAttr(OH_AVBuffer *buffer, OH_AVCodecBufferAttr *attr)
__attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AVBuffer_SetBufferAttr(OH_AVBuffer *buffer, const OH_AVCodecBufferAttr *attr)
__attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVFormat *OH_AVBuffer_GetParameter(OH_AVBuffer *buffer) __attribute__((__availability__(ohos, introduced=11.0.0)));

OH_AVErrCode OH_AVBuffer_SetParameter(OH_AVBuffer *buffer, const OH_AVFormat *format)
__attribute__((__availability__(ohos, introduced=11.0.0)));

uint8_t *OH_AVBuffer_GetAddr(OH_AVBuffer *buffer) __attribute__((__availability__(ohos, introduced=11.0.0)));

int32_t OH_AVBuffer_GetCapacity(OH_AVBuffer *buffer) __attribute__((__availability__(ohos, introduced=11.0.0)));

OH_NativeBuffer *OH_AVBuffer_GetNativeBuffer(OH_AVBuffer *buffer)
__attribute__((__availability__(ohos, introduced=11.0.0)));
```

- `OH_AVBuffer_GetAddr` → `uint8_t*` virtual address of the **whole buffer**, `NULL` on failure.
- `OH_AVBuffer_GetCapacity` → capacity in **bytes**, `-1` on failure (this is capacity, *not* the valid payload length).
- Valid payload length is `attr.size` from `OH_AVBuffer_GetBufferAttr`; the payload starts at `GetAddr(buffer) + attr.offset`.
- `OH_AVBuffer_Create`/`Destroy` are for buffers **you** allocate (e.g. to receive a demuxed sample). **Never** destroy a buffer delivered by a codec callback — release those with `OH_AudioCodec_FreeOutputBuffer(codec, index)`.
- `OH_AVBuffer_GetParameter` returns an `OH_AVFormat*` that you must `OH_AVFormat_Destroy`.

### OH_AVMemory (`libnative_media_core.so`) — deprecated since 11, legacy only

```c
typedef struct OH_AVMemory OH_AVMemory;

OH_AVMemory *OH_AVMemory_Create(int32_t size) __attribute__((__availability__(ohos, introduced=10.0.0)));

uint8_t *OH_AVMemory_GetAddr(struct OH_AVMemory *mem) __attribute__((__availability__(ohos, introduced=9.0.0)));

int32_t OH_AVMemory_GetSize(struct OH_AVMemory *mem) __attribute__((__availability__(ohos, introduced=9.0.0)));

OH_AVErrCode OH_AVMemory_Destroy(struct OH_AVMemory *mem) __attribute__((__availability__(ohos, introduced=10.0.0)));
```

There is **no** `OH_AVMemory_GetCapacity`; the modern equivalents are `OH_AVBuffer_GetAddr` / `OH_AVBuffer_GetCapacity`.

---

## 5. Format keys and getters

**Important structural fact:** in `native_avcodec_base.h` the `OH_MD_KEY_*` and `OH_AVCODEC_MIMETYPE_*` names are **not `#define`s**. They are exported data symbols:

```c
extern const char *OH_MD_KEY_AUD_SAMPLE_RATE __attribute__((__availability__(ohos, introduced=9.0.0)));
```

(same pattern for every key/MIME). I verified with symbol extraction that these data symbols are exported by **`libnative_media_codecbase.so`** (not by `libnative_media_core.so`). The literal string values are therefore **not present in the headers or in the stub `.so` files**; the values below are taken verbatim from upstream OpenHarmony `frameworks/native/capi/avcodec/native_avcodec_base.cpp` (branch `OpenHarmony-7.0-Beta1`), which is the implementation of exactly these exported variables. Prefer using the **symbolic names** in code, never the literals.

| Symbol (exact) | Value (string) | Type | Where used |
|---|---|---|---|
| `OH_MD_KEY_AUD_SAMPLE_RATE` | `"sample_rate"` | int32_t | configure + query |
| `OH_MD_KEY_AUD_CHANNEL_COUNT` | `"channel_count"` | int32_t | configure + query |
| `OH_MD_KEY_AUDIO_SAMPLE_FORMAT` | `"audio_sample_format"` | int32_t (`OH_BitsPerSample`) | configure + query |
| `OH_MD_KEY_CODEC_MIME` | `"codec_mime"` | char* | track format query |
| `OH_MD_KEY_TRACK_TYPE` | `"track_type"` | int32_t (`OH_MediaType`) | track format query |
| `OH_MD_KEY_TRACK_COUNT` | `"track_count"` | int32_t | source format query |
| `OH_MD_KEY_CODEC_CONFIG` | `"codec_config"` | uint8_t* | track format (extraData / Vorbis headers) |
| `OH_MD_KEY_BITRATE` | `"bitrate"` | int64_t | track format |
| `OH_MD_KEY_MAX_INPUT_SIZE` | `"max_input_size"` | int32_t | configure (optional) |
| `OH_MD_KEY_AAC_IS_ADTS` | `"aac_is_adts"` | int32_t | configure (AAC) |
| `OH_MD_KEY_BLOCK_ALIGN` | `"audio_block_align"` | int32_t | configure (WMAV1/V2/PRO only) |
| `OH_MD_KEY_ENABLE_SYNC_MODE` | `"enable_sync_mode"` | int32_t | configure (sync mode) |
| `OH_MD_KEY_CHANNEL_LAYOUT` | `"channel_layout"` | int64_t (`OH_AudioChannelLayout`) | encoders |
| `OH_MD_KEY_IDENTIFICATION_HEADER` | `"identification_header"` | uint8_t* | Vorbis decoder |
| `OH_MD_KEY_SETUP_HEADER` | `"setup_header"` | uint8_t* | Vorbis decoder |
| `OH_MD_KEY_DURATION` | `"duration"` | int64_t | source format |

⚠️ The traps: the keys are **`sample_rate`** and **`channel_count`** — *not* `"audio_sample_rate"` / `"audio_channel_count"`. There is **no** `OH_MD_KEY_AUD_SAMPLE_FORMAT`; the sample-format key is **`OH_MD_KEY_AUDIO_SAMPLE_FORMAT`**. Also there is no `OH_MD_KEY_SAMPLE_RATE`.

### Sample-format enum — EXACT (`native_avcodec_base.h`)

```c
typedef enum OH_BitsPerSample {
    SAMPLE_U8 = 0,
    SAMPLE_S16LE = 1,
    SAMPLE_S24LE = 2,
    SAMPLE_S32LE = 3,
    SAMPLE_F32LE = 4,
    SAMPLE_U8P = 5,
    SAMPLE_S16P = 6,
    SAMPLE_S24P = 7,
    SAMPLE_S32P = 8,
    SAMPLE_F32P = 9,
    INVALID_WIDTH = -1
} OH_BitsPerSample;
```

The non-`P` members are **interleaved**; the `*P` members are **planar**. Request interleaved PCM by setting `OH_MD_KEY_AUDIO_SAMPLE_FORMAT` to `SAMPLE_S16LE` (or `SAMPLE_F32LE`) in the configure format.

### Getters — EXACT signatures (`native_avformat.h`)

```c
bool OH_AVFormat_GetIntValue(struct OH_AVFormat *format, const char *key, int32_t *out)
__attribute__((__availability__(ohos, introduced=9.0.0)));

bool OH_AVFormat_GetUintValue(struct OH_AVFormat *format, const char *key, uint32_t *out)
__attribute__((__availability__(ohos, introduced=23.0.0)));

bool OH_AVFormat_GetLongValue(struct OH_AVFormat *format, const char *key, int64_t *out)
__attribute__((__availability__(ohos, introduced=9.0.0)));

bool OH_AVFormat_GetFloatValue(struct OH_AVFormat *format, const char *key, float *out)
__attribute__((__availability__(ohos, introduced=9.0.0)));

bool OH_AVFormat_GetDoubleValue(struct OH_AVFormat *format, const char *key, double *out)
__attribute__((__availability__(ohos, introduced=9.0.0)));

bool OH_AVFormat_GetStringValue(struct OH_AVFormat *format, const char *key, const char **out)
__attribute__((__availability__(ohos, introduced=9.0.0)));

bool OH_AVFormat_GetBuffer(struct OH_AVFormat *format, const char *key, uint8_t **addr, size_t *size)
__attribute__((__availability__(ohos, introduced=9.0.0)));

bool OH_AVFormat_GetIntBuffer(struct OH_AVFormat *format, const char *key, int32_t **addr, size_t *size)
__attribute__((__availability__(ohos, introduced=20.0.0)));
```

There is **no** `OH_AVFormat_GetBoolValue`. All getters return `bool` (`false` = key absent / wrong type / value too long; `GetStringValue` fails if the string exceeds 256 bytes). Corresponding setters: `OH_AVFormat_SetIntValue/SetUintValue(23+)/SetLongValue/SetFloatValue/SetDoubleValue/SetStringValue/SetBuffer/SetIntBuffer(20+)`, plus `OH_AVFormat_Create()`, `OH_AVFormat_CreateAudioFormat(mimeType, sampleRate, channelCount)`, `OH_AVFormat_Copy`, and `void OH_AVFormat_Destroy(struct OH_AVFormat *format)`.

### Reading the decoded PCM format

After `Start` (and on every `OH_AVCodecOnStreamChanged`), call:

```c
OH_AVFormat *out = OH_AudioCodec_GetOutputDescription(codec);   /* must OH_AVFormat_Destroy(out) */
int32_t sr = 0, ch = 0, sf = 0;
OH_AVFormat_GetIntValue(out, OH_MD_KEY_AUD_SAMPLE_RATE, &sr);
OH_AVFormat_GetIntValue(out, OH_MD_KEY_AUD_CHANNEL_COUNT, &ch);
OH_AVFormat_GetIntValue(out, OH_MD_KEY_AUDIO_SAMPLE_FORMAT, &sf);   /* OH_BitsPerSample */
OH_AVFormat_Destroy(out);
```

---

## 6. Error codes — `OH_AVErrCode` (`native_averrors.h`)

```c
typedef enum OH_AVErrCode {
    AV_ERR_OK = 0,
    AV_ERR_NO_MEMORY = 1,
    AV_ERR_OPERATE_NOT_PERMIT = 2,
    AV_ERR_INVALID_VAL = 3,
    AV_ERR_IO = 4,
    AV_ERR_TIMEOUT = 5,
    AV_ERR_UNKNOWN = 6,
    AV_ERR_SERVICE_DIED = 7,
    AV_ERR_INVALID_STATE = 8,
    AV_ERR_UNSUPPORT = 9,
    AV_ERR_INPUT_DATA_ERROR = 10,
    AV_ERR_UNSUPPORTED_FORMAT = 11,
    AV_ERR_EXTEND_START = 100,
    AV_ERR_DRM_BASE = 200,
    AV_ERR_DRM_DECRYPT_FAILED = 201,
    AV_ERR_VIDEO_BASE = 300,
    AV_ERR_VIDEO_UNSUPPORTED_COLOR_SPACE_CONVERSION = 301,
    AV_ERR_IO_CANNOT_FIND_HOST = 5411001,
    AV_ERR_IO_CONNECTION_TIMEOUT = 5411002,
    AV_ERR_IO_NETWORK_ABNORMAL = 5411003,
    AV_ERR_IO_NETWORK_UNAVAILABLE = 5411004,
    AV_ERR_IO_NO_PERMISSION = 5411005,
    AV_ERR_IO_NETWORK_ACCESS_DENIED = 5411006,
    AV_ERR_IO_RESOURCE_NOT_FOUND = 5411007,
    AV_ERR_IO_SSL_CLIENT_CERT_NEEDED = 5411008,
    AV_ERR_IO_SSL_CONNECT_FAIL = 5411009,
    AV_ERR_IO_SSL_SERVER_CERT_UNTRUSTED = 5411010,
    AV_ERR_IO_UNSUPPORTED_REQUEST = 5411011,
    AV_ERR_IO_CLEARTEXT_NOT_PERMITTED = 5411012,
    AV_ERR_STREAM_CHANGED = 5410005,
    AV_ERR_TRY_AGAIN_LATER = 5410006,
    AV_ERR_SUPER_RESOLUTION_UNSUPPORTED = 5410003,
    AV_ERR_SUPER_RESOLUTION_NOT_ENABLED = 5410004,
} OH_AVErrCode;
```

Decode-loop relevant subset: `AV_ERR_OK = 0`; "try later / again" = **`AV_ERR_TRY_AGAIN_LATER = 5410006`** (sync mode only); format changed = `AV_ERR_STREAM_CHANGED = 5410005`; invalid state = `AV_ERR_INVALID_STATE = 8`; unsupported = `AV_ERR_UNSUPPORT = 9`; unsupported format = `AV_ERR_UNSUPPORTED_FORMAT = 11`; no memory = `AV_ERR_NO_MEMORY = 1`; invalid argument = `AV_ERR_INVALID_VAL = 3`.

**There is NO end-of-stream error code.** EOS is a *buffer flag*, not an `OH_AVErrCode`. `AV_ERR_UNKNOWN (6)` from `OH_AVDemuxer_ReadSampleBuffer` is the normal "no more frames / parse failed" signal at EOF.

---

## 7. End-of-stream signalling

Input side (this is the whole mechanism):

```c
OH_AVCodecBufferAttr attr = {0};
attr.size  = 0;                          /* keep the size you were going to send, or 0; OHOS samples use 0 or 1 */
attr.flags = AVCODEC_BUFFER_FLAGS_EOS;   /* value 1 */
OH_AVBuffer_SetBufferAttr(buffer, &attr);          /* buffer came from OH_AVCodecOnNeedInputBuffer */
OH_AudioCodec_PushInputBuffer(codec, index);
```

- The flag enum is `OH_AVCodecBufferFlags`, member `AVCODEC_BUFFER_FLAGS_EOS` (numeric value **1**, i.e. `1 << 0`). There is no separate `OH_AVCodecBufferFlags::EOS` alias.
- For the deprecated family the equivalent is `OH_AudioDecoder_PushInputData(codec, index, attr)` with `attr.flags = AVCODEC_BUFFER_FLAGS_EOS` (attr passed by value).
- You must send EOS only after all real frames have been pushed, and you must still push *a* buffer with the EOS flag — omitting it leaves the decoder waiting forever.

Output side:

```c
OH_AVCodecBufferAttr attr = {0};
OH_AVBuffer_GetBufferAttr(buffer, &attr);
if (attr.flags & AVCODEC_BUFFER_FLAGS_EOS) { /* drain complete */ }
```

Official samples test `attr.flags == AVCODEC_BUFFER_FLAGS_EOS`; testing the bit with `&` is stricter and safer (other flags such as `AVCODEC_BUFFER_FLAGS_SYNC_FRAME`/`CODEC_DATA` may be OR-ed in). Always call `OH_AudioCodec_FreeOutputBuffer(codec, index)` for every output buffer, including the EOS one.

---

## 8. Libraries for `target_link_libraries`

Real files present in the sysroot lib dirs (identical names in all three ABIs `aarch64-linux-ohos`, `arm-linux-ohos`, `x86_64-linux-ohos`):

```
libnative_media_avsource.so
libnative_media_avdemuxer.so
libnative_media_acodec.so
libnative_media_adec.so
libnative_media_aenc.so
libnative_media_vdec.so
libnative_media_venc.so
libnative_media_codecbase.so
libnative_media_core.so
libnative_media_avmuxer.so
libnative_media_avcencinfo.so
```

(That is the complete `libnative_media_*` set; note there is no `libnative_media_videobase.so` even though `native_avcodec_videobase.h` exists — that header declares `@library libnative_media_codecbase.so`.)

Use (OHOS CMake convention is to pass the full `lib*.so` name):

```cmake
target_link_libraries(your_target PUBLIC
    libnative_media_avsource.so     # OH_AVSource_*
    libnative_media_avdemuxer.so    # OH_AVDemuxer_*
    libnative_media_acodec.so       # OH_AudioCodec_*   (recommended audio decoder)
    libnative_media_codecbase.so    # OH_MD_KEY_*, OH_AVCODEC_MIMETYPE_*, OH_BitsPerSample, OH_MediaType
    libnative_media_core.so)        # OH_AVBuffer_*, OH_AVMemory_*, OH_AVFormat_*, OH_AVErrCode
```

If you deliberately use the deprecated family instead, swap `libnative_media_acodec.so` → `libnative_media_adec.so`.

Which .so actually defines what — **verified by extracting the symbol tables of the three ABI copies of the stubs**:

| Library | Symbols found |
|---|---|
| `libnative_media_avsource.so` | `OH_AVSource_CreateWithDataSource`, `_CreateWithDataSourceExt`, `_CreateWithFD`, `_CreateWithURI`, `_Destroy`, `_GetCustomMetadataFormat`, `_GetSourceFormat`, `_GetTrackFormat` |
| `libnative_media_avdemuxer.so` | `OH_AVDemuxer_CreateWithSource`, `_Destroy`, `_GetMediaKeySystemInfo`, `_ReadSample`, `_ReadSampleBuffer`, `_SeekToTime`, `_SelectTrackByID`, `_SetDemuxerMediaKeySystemInfoCallback`, `_SetMediaKeySystemInfoCallback`, `_UnselectTrackByID` |
| `libnative_media_acodec.so` | `OH_AudioCodec_Configure`, `_CreateByMime`, `_CreateByName`, `_Destroy`, `_Flush`, `_FreeOutputBuffer`, `_GetInputBuffer`, `_GetOutputBuffer`, `_GetOutputDescription`, `_IsValid`, `_Prepare`, `_PushInputBuffer`, `_QueryInputBuffer`, `_QueryOutputBuffer`, `_RegisterCallback`, `_Reset`, `_SetDecryptionConfig`, `_SetParameter`, `_Start`, `_Stop` |
| `libnative_media_adec.so` | `OH_AudioDecoder_Configure`, `_CreateByMime`, `_CreateByName`, `_Destroy`, `_Flush`, `_FreeOutputData`, `_GetOutputDescription`, `_IsValid`, `_Prepare`, `_PushInputData`, `_Reset`, `_SetCallback`, `_SetParameter`, `_Start`, `_Stop` |
| `libnative_media_core.so` | `OH_AVBuffer_Create/_Destroy/_GetAddr/_GetBufferAttr/_GetCapacity/_GetNativeBuffer/_GetParameter/_SetBufferAttr/_SetParameter`, `OH_AVMemory_Create/_Destroy/_GetAddr/_GetSize`, all `OH_AVFormat_*` |
| `libnative_media_codecbase.so` | **all** `OH_AVCODEC_MIMETYPE_*` data symbols and all `OH_MD_KEY_*` data symbols (confirmed e.g. `OH_MD_KEY_AUD_SAMPLE_RATE`, `OH_MD_KEY_AUD_CHANNEL_COUNT`, `OH_MD_KEY_AUDIO_SAMPLE_FORMAT`, `OH_MD_KEY_CODEC_MIME`, `OH_MD_KEY_TRACK_TYPE`) |

Consequence: any translation unit that references `OH_MD_KEY_AUD_SAMPLE_RATE` / `OH_AVCODEC_MIMETYPE_AUDIO_AAC` **must link `libnative_media_codecbase.so`**, otherwise you get an undefined-symbol link error (these are ordinary exported variables, not compile-time macros).

---

## 9. MIME strings for common audio codecs

Declared in `native_avcodec_base.h` as `extern const char *` (examples of the exact declarations):

```c
extern const char *OH_AVCODEC_MIMETYPE_AUDIO_AAC __attribute__((__availability__(ohos, introduced=9.0.0)));
extern const char *OH_AVCODEC_MIMETYPE_AUDIO_FLAC __attribute__((__availability__(ohos, introduced=10.0.0)));
extern const char *OH_AVCODEC_MIMETYPE_AUDIO_VORBIS __attribute__((__availability__(ohos, introduced=10.0.0)));
extern const char *OH_AVCODEC_MIMETYPE_AUDIO_MPEG __attribute__((__availability__(ohos, introduced=10.0.0)));
extern const char *OH_AVCODEC_MIMETYPE_AUDIO_OPUS __attribute__((__availability__(ohos, introduced=11.0.0)));
extern const char *OH_AVCODEC_MIMETYPE_AUDIO_RAW __attribute__((__availability__(ohos, introduced=18.0.0)));
```

Values (verified from upstream OpenHarmony `frameworks/native/capi/avcodec/native_avcodec_base.cpp`, `OpenHarmony-7.0-Beta1` — these are the definitions of the very symbols the SDK exports):

| Constant (exact) | String value | Since |
|---|---|---|
| `OH_AVCODEC_MIMETYPE_AUDIO_AAC` | `"audio/mp4a-latm"` | 9 |
| `OH_AVCODEC_MIMETYPE_AUDIO_MPEG` (MP3) | `"audio/mpeg"` | 10 |
| `OH_AVCODEC_MIMETYPE_AUDIO_FLAC` | `"audio/flac"` | 10 |
| `OH_AVCODEC_MIMETYPE_AUDIO_VORBIS` | `"audio/vorbis"` | 10 |
| `OH_AVCODEC_MIMETYPE_AUDIO_OPUS` | `"audio/opus"` | 11 |
| `OH_AVCODEC_MIMETYPE_AUDIO_RAW` (raw PCM) | `"audio/raw"` | 18 |
| `OH_AVCODEC_MIMETYPE_AUDIO_G711MU` | `"audio/g711mu"` | 11 |
| `OH_AVCODEC_MIMETYPE_AUDIO_G711A` | `"audio/g711a"` | 20 |
| `OH_AVCODEC_MIMETYPE_AUDIO_AMR_NB` | `"audio/3gpp"` | 11 |
| `OH_AVCODEC_MIMETYPE_AUDIO_AMR_WB` | `"audio/amr-wb"` | 11 |
| `OH_AVCODEC_MIMETYPE_AUDIO_APE` | `"audio/x-ape"` | 12 |
| `OH_AVCODEC_MIMETYPE_AUDIO_ALAC` | `"audio/alac"` | 22 |
| `OH_AVCODEC_MIMETYPE_AUDIO_AC3` | `"audio/ac3"` | 22 |
| `OH_AVCODEC_MIMETYPE_AUDIO_EAC3` | `"audio/eac3"` | 22 |
| `OH_AVCODEC_MIMETYPE_AUDIO_WMAV1` / `_WMAV2` / `_WMAPRO` | `"audio/wmav1"` / `"audio/wmav2"` / `"audio/wmapro"` | 22 |
| `OH_AVCODEC_MIMETYPE_AUDIO_GSM` / `_GSM_MS` | `"audio/gsm"` / `"audio/gsm_ms"` | 22 |
| `OH_AVCODEC_MIMETYPE_AUDIO_VIVID` | `"audio/av3a"` | 11 |
| `OH_AVCODEC_MIMETYPE_AUDIO_ILBC` | `"audio/ilbc"` | 23 |
| `OH_AVCODEC_MIMETYPE_AUDIO_TRUEHD` | `"audio/truehd"` | 23 |
| `OH_AVCODEC_MIMETYPE_AUDIO_DVAUDIO` / `_DTS` / `_COOK` | `"audio/dvaudio"` / `"audio/dts"` / `"audio/cook"` | 23 |
| `OH_AVCODEC_MIMETYPE_AUDIO_TWINVQ` | `"audio/twinvq"` | 23 |

Note: the official doc for these headers lists `OH_AVCODEC_MIMETYPE_AUDIO_OPUS` with the remark that the specification "is not available yet" on some releases; the constant and its value exist, but availability of the underlying decoder is device-dependent — check with `OH_AVCodec_GetCapability(mime, false)` (`native_avcapability.h`, `libnative_media_codecbase.so`) rather than assuming.

Do **not** hardcode these strings; pass the constants to `OH_AudioCodec_CreateByMime` and compare the track's `OH_MD_KEY_CODEC_MIME` string against the constants with `strcmp`.

---

## 10. Minimal correct call order: whole audio file → interleaved PCM in memory

Recommended family: `OH_AudioCodec_*` + `OH_AVCodecCallback` (async). States: **Created → Configured → Prepared → Running**.

1. **Open the file yourself** (there is no path API):
   `fd = open(path, O_RDONLY)`; `stat()` → `fileSize`.
2. `OH_AVSource_CreateWithFD(fd, 0, fileSize)` → `source`. *(nullptr = fail)*
3. `srcFmt = OH_AVSource_GetSourceFormat(source)`; `OH_AVFormat_GetIntValue(srcFmt, OH_MD_KEY_TRACK_COUNT, &trackCount)`; `OH_AVFormat_Destroy(srcFmt)`.
4. Loop `i = 0 … trackCount-1`:
   `tf = OH_AVSource_GetTrackFormat(source, i)`;
   `OH_AVFormat_GetIntValue(tf, OH_MD_KEY_TRACK_TYPE, &trackType)`;
   if `trackType == MEDIA_TYPE_AUD` → keep this `i` and this `tf` (or `OH_AVFormat_Copy` it into your own configure format); read `OH_MD_KEY_CODEC_MIME` (`const char*`), `OH_MD_KEY_AUD_SAMPLE_RATE`, `OH_MD_KEY_AUD_CHANNEL_COUNT`, and `OH_MD_KEY_CODEC_CONFIG` (extraData — required for Vorbis: `OH_MD_KEY_IDENTIFICATION_HEADER`/`OH_MD_KEY_SETUP_HEADER`, and for AAC LATM).
   `OH_AVFormat_Destroy(tf)` for every track you don't keep.
5. `demuxer = OH_AVDemuxer_CreateWithSource(source)`. *(nullptr = fail)*
6. `OH_AVDemuxer_SelectTrackByID(demuxer, audioTrackIndex)` — **required before any read**; otherwise `ReadSampleBuffer` returns `AV_ERR_OPERATE_NOT_PERMIT`.
7. (Optional) `OH_AVDemuxer_SeekToTime(demuxer, 0, SEEK_MODE_CLOSEST_SYNC)`.
8. Build the configure format: `OH_AVFormat_Create()` (or copy the track format) and set, at minimum:
   `OH_AVFormat_SetIntValue(fmt, OH_MD_KEY_AUD_SAMPLE_RATE, sr)`;
   `OH_AVFormat_SetIntValue(fmt, OH_MD_KEY_AUD_CHANNEL_COUNT, ch)`;
   `OH_AVFormat_SetIntValue(fmt, OH_MD_KEY_AUDIO_SAMPLE_FORMAT, SAMPLE_S16LE)` ← this is what makes the output **interleaved 16-bit**;
   optional: `OH_MD_KEY_BITRATE`, `OH_MD_KEY_MAX_INPUT_SIZE`, `OH_MD_KEY_AAC_IS_ADTS`, `OH_MD_KEY_CODEC_CONFIG`, `OH_MD_KEY_BLOCK_ALIGN` (WMA), `OH_MD_KEY_ENABLE_SYNC_MODE`.
9. `codec = OH_AudioCodec_CreateByMime(mime, /*isEncoder=*/false)` → state **Created**.
10. `OH_AudioCodec_RegisterCallback(codec, cb, userData)` — **must be before `Prepare`**. Queue the `(index, OH_AVBuffer*)` pairs reported by `OH_AVCodecOnNeedInputBuffer` and `OH_AVCodecOnNewOutputBuffer` (callbacks must not block or call codec APIs).
11. `OH_AudioCodec_Configure(codec, fmt)` → **Configured**. (`OH_AVFormat_Destroy(fmt)` afterwards if you created it.)
12. `OH_AudioCodec_Prepare(codec)` → **Prepared**.
13. `OH_AudioCodec_Start(codec)` → **Running**. From here the codec fires `OH_AVCodecOnNeedInputBuffer` repeatedly.
14. **Input loop** (each time `OH_AVCodecOnNeedInputBuffer(codec, index, buffer, userData)` fires):
    `ret = OH_AVDemuxer_ReadSampleBuffer(demuxer, audioTrackIndex, buffer);`
    - `ret == AV_ERR_OK` → `OH_AVBuffer_GetBufferAttr(buffer, &attr)`; if `attr.size > 0` keep the attrs as filled by the demuxer (pts/size/offset) and call `OH_AudioCodec_PushInputBuffer(codec, index)`. If the demuxer reports `attr.flags & AVCODEC_BUFFER_FLAGS_EOS`, push it as is.
    - `ret != AV_ERR_OK` (typically `AV_ERR_UNKNOWN` at end of file, or `AV_ERR_NO_MEMORY` if capacity is too small) → you have reached the end: set `attr.size = 0; attr.flags = AVCODEC_BUFFER_FLAGS_EOS;` via `OH_AVBuffer_SetBufferAttr(buffer, &attr)` and call `OH_AudioCodec_PushInputBuffer(codec, index)`. **This is the mandatory EOS step.**
    - Alternative if you'd rather read into your own buffer: `OH_AVBuffer_Create(cap)` + `ReadSampleBuffer` + `memcpy(OH_AVBuffer_GetAddr(src), OH_AVBuffer_GetAddr(dst), attr.size)` — costs a copy.
15. **Output loop** (each time `OH_AVCodecOnNewOutputBuffer(codec, index, buffer, userData)` fires):
    `OH_AVBuffer_GetBufferAttr(buffer, &attr)`; append `attr.size` bytes from `OH_AVBuffer_GetAddr(buffer) + attr.offset` to your PCM `std::vector` (`SAMPLE_S16LE` ⇒ stride = channelCount × 2 bytes, already interleaved);
    check `attr.flags & AVCODEC_BUFFER_FLAGS_EOS` → decoding finished;
    **always** call `OH_AudioCodec_FreeOutputBuffer(codec, index)` (failing to free stalls the pipeline).
16. (Optional) `OH_AVFormat *out = OH_AudioCodec_GetOutputDescription(codec)` → read `OH_MD_KEY_AUD_SAMPLE_RATE` / `OH_MD_KEY_AUD_CHANNEL_COUNT` / `OH_MD_KEY_AUDIO_SAMPLE_FORMAT` to confirm the actual PCM layout; `OH_AVFormat_Destroy(out)`. Also handle `OH_AVCodecOnStreamChanged` the same way (fires for AAC/FLAC/MP3/Vorbis when rate/channels/format change mid-stream, API 15+).
17. Teardown, in this order:
    `OH_AudioCodec_Stop(codec)` (Running → stopped),
    `OH_AudioCodec_Destroy(codec)` (do **not** call twice; set the pointer to `nullptr`),
    `OH_AVDemuxer_Destroy(demuxer)`,
    `OH_AVSource_Destroy(source)`,
    `close(fd)`.
   (`Flush` keeps the codec running after clearing queues and requires a following `Start`; `Reset` returns the codec to the initialised state and requires `Configure` again. Neither is needed for a one-shot whole-file decode.)

Callback firing expectations: `OH_AVCodecOnError` any time (log and abort); `OH_AVCodecOnStreamChanged` only on mid-stream format change; `OH_AVCodecOnNeedInputBuffer` first fires **after** `Start` (it is not raised at `Created`/`Configured`/`Prepared`); `OH_AVCodecOnNewOutputBuffer` fires only after you have pushed at least one input buffer, and continues until the EOS buffer is drained out — the output EOS buffer is delivered **after** the input EOS buffer was pushed.

---

## 11. Things that do NOT exist (do not invent these)

- No `OH_AVSource_CreateWithPath` / file-path source constructor. Use `open()` + `OH_AVSource_CreateWithFD`.
- No `OH_AudioDecoder_RegisterCallback` (only `OH_AudioDecoder_SetCallback`).
- No `OH_MD_KEY_AUD_SAMPLE_FORMAT`. The correct name is `OH_MD_KEY_AUDIO_SAMPLE_FORMAT` (`"audio_sample_format"`).
- No `OH_MD_KEY_SAMPLE_RATE` / `OH_MD_KEY_CHANNEL_COUNT`; the names are `OH_MD_KEY_AUD_SAMPLE_RATE` (`"sample_rate"`) and `OH_MD_KEY_AUD_CHANNEL_COUNT` (`"channel_count"`).
- No `AV_ERR_END_OF_STREAM` / `AV_ERR_EOS`; EOS is `AVCODEC_BUFFER_FLAGS_EOS`.
- No `OH_AVFormat_GetBoolValue`, no `OH_AVMemory_GetCapacity`.
- No `OH_AVCodecBufferAttr.attr` union, no `OH_AVBuffer_GetSize`; length comes from `OH_AVCodecBufferAttr::size`.
- `media_types.h` contains only `OH_Core_HdrType { OH_CORE_HDR_TYPE_NONE = 0, OH_CORE_HDR_TYPE_VIVID = 1 }` — nothing related to audio decoding.
- `avmedia_base.h` contains only `OH_AVMedia_SeekMode` (`OH_AVMEDIA_SEEK_NEXT_SYNC = 0`, `OH_AVMEDIA_SEEK_PREVIOUS_SYNC = 1`, `OH_AVMEDIA_SEEK_CLOSEST_SYNC = 2`, `OH_AVMEDIA_SEEK_CLOSEST = 3`) — unrelated to the demuxer's `OH_AVSeekMode`.
- `avcodec_audio_channel_layout.h` only holds the **deprecated** `uint64_t AudioChannelLayout` enum (`UNKNOWN_CHANNEL_LAYOUT`, `MONO`, `STEREO`, …) whose `@useinstead` is `OH_AudioChannelLayout`, and `OH_AudioChannelLayout` is defined in **`multimedia/native_audio_channel_layout.h`** (`CH_LAYOUT_UNKNOWN = 0ULL`, `CH_LAYOUT_MONO`, `CH_LAYOUT_STEREO`, …). `OH_MD_KEY_CHANNEL_LAYOUT` is documented as encoder-only.
- The `OH_MD_KEY_*` / `OH_AVCODEC_MIMETYPE_*` **literal values are not present in the SDK headers or in the stub `.so` files at all** (they are exported `const char *` data symbols in `libnative_media_codecbase.so`, with no embedded strings in the stubs). Values quoted in §5/§9 come from upstream OpenHarmony source (`frameworks/native/capi/avcodec/native_avcodec_base.cpp`, `OpenHarmony-7.0-Beta1`).

---

### Sources for the non-header string values

- [`native_avcodec_base.cpp` @ OpenHarmony-7.0-Beta1 (raw)](https://raw.gitcode.com/openharmony/multimedia_av_codec/raw/OpenHarmony-7.0-Beta1/frameworks/native/capi/avcodec/native_avcodec_base.cpp) — authoritative values of every `OH_MD_KEY_*` and `OH_AVCODEC_MIMETYPE_*` symbol.
- [`avcodec_mime_type.h` @ OpenHarmony-7.0-Beta1 (raw)](https://raw.gitcode.com/openharmony/multimedia_av_codec/raw/OpenHarmony-7.0-Beta1/interfaces/inner_api/native/avcodec_mime_type.h) — cross-check of the MIME literals and the audio decode support table.
- [OpenHarmony docs: Audio Decoding (media/avcodec/audio-decoding.md)](https://raw.gitcode.com/openharmony/docs/raw/master/en/application-dev/media/avcodec/audio-decoding.md) — official call order, CMake link list, EOS handling.
- [OpenHarmony docs: Media Data Demultiplexing](https://raw.gitcode.com/openharmony/docs/raw/master/en/application-dev/media/avcodec/audio-video-demuxer.md) — official FD/demuxer flow and CMake link list.
- [OpenHarmony sample `avcodec_audio_avbuffer_decoder_demo.cpp`](https://raw.gitcode.com/openharmony/multimedia_av_codec/raw/master/test/nativedemo/audio_demo/avcodec_audio_avbuffer_decoder_demo.cpp) — reference EOS/flag handling.
