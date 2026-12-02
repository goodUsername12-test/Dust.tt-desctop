#pragma once

#include <cstddef>

#ifdef _WIN32
#ifdef DUSTCODE_NATIVE_EXPORTS
#define DUSTCODE_API __declspec(dllexport)
#else
#define DUSTCODE_API
#endif
#else
#define DUSTCODE_API __attribute__((visibility("default")))
#endif

extern "C" {

struct DcHandle;

typedef void (*DcEventCallback)(const char* event_json_utf8, void* userdata);

DUSTCODE_API const char* dc_version(void);
DUSTCODE_API DcHandle* dc_create(const char* config_path_utf8, const char* workdir_utf8);
DUSTCODE_API void dc_destroy(DcHandle* handle);
DUSTCODE_API void dc_set_event_callback(DcHandle* handle, DcEventCallback callback, void* userdata);
DUSTCODE_API char* dc_call_json(DcHandle* handle, const char* command_json_utf8);
DUSTCODE_API void dc_free_string(char* str);

}  // extern "C"
