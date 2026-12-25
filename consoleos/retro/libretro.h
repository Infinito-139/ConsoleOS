#ifndef _arcadeos_libretro_h
#define _arcadeos_libretro_h

// Minimal self-contained libretro ABI subset used by ArcadeOS to host
// libretro cores such as mame2003-plus on bare-metal ARM32 (Circle).

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RETRO_API_VERSION 1

#define RETRO_DEVICE_NONE         0
#define RETRO_DEVICE_JOYPAD       1
#define RETRO_DEVICE_KEYBOARD     3
#define RETRO_DEVICE_SUBCLASS(base, id) ((((id) + 1u) << 8) | (base))

#define RETROK_TAB                9
#define RETROK_F2                 283

#define RETRO_DEVICE_ID_JOYPAD_B      0
#define RETRO_DEVICE_ID_JOYPAD_Y      1
#define RETRO_DEVICE_ID_JOYPAD_SELECT 2
#define RETRO_DEVICE_ID_JOYPAD_START  3
#define RETRO_DEVICE_ID_JOYPAD_UP     4
#define RETRO_DEVICE_ID_JOYPAD_DOWN   5
#define RETRO_DEVICE_ID_JOYPAD_LEFT   6
#define RETRO_DEVICE_ID_JOYPAD_RIGHT  7
#define RETRO_DEVICE_ID_JOYPAD_A      8
#define RETRO_DEVICE_ID_JOYPAD_X      9
#define RETRO_DEVICE_ID_JOYPAD_L      10
#define RETRO_DEVICE_ID_JOYPAD_R      11
#define RETRO_DEVICE_ID_JOYPAD_L2     12
#define RETRO_DEVICE_ID_JOYPAD_R2     13

enum retro_pixel_format
{
    RETRO_PIXEL_FORMAT_0RGB1555 = 0,
    RETRO_PIXEL_FORMAT_XRGB8888 = 1,
    RETRO_PIXEL_FORMAT_RGB565   = 2,
    RETRO_PIXEL_FORMAT_UNKNOWN  = 0x7FFFFFFF
};

enum retro_log_level
{
    RETRO_LOG_DEBUG = 0,
    RETRO_LOG_INFO,
    RETRO_LOG_WARN,
    RETRO_LOG_ERROR
};

typedef void (*retro_log_printf_t)(enum retro_log_level level, const char *fmt, ...);

struct retro_log_callback
{
    retro_log_printf_t log;
};

struct retro_variable
{
    const char *key;
    const char *value;
};

struct retro_system_info
{
    const char *library_name;
    const char *library_version;
    const char *valid_extensions;
    int need_fullpath;
    int block_extract;
};

struct retro_game_geometry
{
    unsigned base_width;
    unsigned base_height;
    unsigned max_width;
    unsigned max_height;
    float aspect_ratio;
};

struct retro_system_timing
{
    double fps;
    double sample_rate;
};

struct retro_system_av_info
{
    struct retro_game_geometry geometry;
    struct retro_system_timing timing;
};

struct retro_game_info
{
    const char *path;
    const void *data;
    size_t size;
    const char *meta;
};

// Environment commands required by mame2003-plus and standard arcade cores.
#define RETRO_ENVIRONMENT_GET_OVERSCAN          2
#define RETRO_ENVIRONMENT_GET_CAN_DUPE          3
#define RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY  9
#define RETRO_MEMORY_SAVE_RAM 0

#define RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE 13
#define RETRO_ENVIRONMENT_SET_PIXEL_FORMAT           10
#define RETRO_ENVIRONMENT_GET_VARIABLE          15
#define RETRO_ENVIRONMENT_SET_VARIABLES         16
#define RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE   17
#define RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME   18
#define RETRO_ENVIRONMENT_GET_LOG_INTERFACE     27
#define RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY    31
#define RETRO_ENVIRONMENT_SET_GEOMETRY          37
#define RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO    32
#define RETRO_ENVIRONMENT_SHUTDOWN              7

typedef int (*retro_environment_t)(unsigned cmd, void *data);
typedef void (*retro_video_refresh_t)(const void *data, unsigned width, unsigned height, size_t pitch);
typedef void (*retro_audio_sample_t)(int16_t left, int16_t right);
typedef size_t (*retro_audio_sample_batch_t)(const int16_t *data, size_t frames);
typedef void (*retro_input_poll_t)(void);
typedef int16_t (*retro_input_state_t)(unsigned port, unsigned device, unsigned index, unsigned id);

typedef int (*retro_set_eject_state_t)(int ejected);
typedef int (*retro_get_eject_state_t)(void);
typedef unsigned (*retro_get_image_index_t)(void);
typedef int (*retro_set_image_index_t)(unsigned index);
typedef unsigned (*retro_get_num_images_t)(void);
typedef int (*retro_replace_image_index_t)(unsigned index, const struct retro_game_info *info);
typedef int (*retro_add_image_index_t)(void);

struct retro_disk_control_callback
{
    retro_set_eject_state_t     set_eject_state;
    retro_get_eject_state_t     get_eject_state;
    retro_get_image_index_t     get_image_index;
    retro_set_image_index_t     set_image_index;
    retro_get_num_images_t      get_num_images;
    retro_replace_image_index_t replace_image_index;
    retro_add_image_index_t     add_image_index;
};

struct retro_core_api
{
    void (*set_environment)(retro_environment_t);
    void (*set_video_refresh)(retro_video_refresh_t);
    void (*set_audio_sample)(retro_audio_sample_t);
    void (*set_audio_sample_batch)(retro_audio_sample_batch_t);
    void (*set_input_poll)(retro_input_poll_t);
    void (*set_input_state)(retro_input_state_t);

    unsigned (*api_version)(void);
    void (*get_system_info)(struct retro_system_info *info);
    void (*get_system_av_info)(struct retro_system_av_info *info);

    void (*init)(void);
    void (*deinit)(void);
    void (*reset)(void);
    void (*run)(void);
    int  (*load_game)(const struct retro_game_info *game);
    void (*unload_game)(void);
    void (*set_controller_port_device)(unsigned port, unsigned device);
    void *(*get_memory_data)(unsigned id);
    size_t (*get_memory_size)(unsigned id);
};

#ifdef __cplusplus
}
#endif

#endif
