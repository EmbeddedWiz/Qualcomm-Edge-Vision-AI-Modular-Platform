#pragma once

// Minimal GStreamer 1.x C ABI declarations.
//
// The VM has the GStreamer runtime plugins but not the -dev package,
// and installing anything is not allowed. The head project only needs a
// handful of stable C entry points, so declare exactly those and link to
// the versioned shared objects. When the -dev package is present the build
// uses the real headers instead (EVISION_GST_HAVE_HEADERS) and this file
// is not included.

#include <cstddef>

extern "C" {

typedef struct _GstElement GstElement;
typedef struct _GstBin GstBin;
typedef struct _GstBus GstBus;
typedef struct _GstMessage GstMessage;
typedef struct _GstSample GstSample;
typedef struct _GstCaps GstCaps;
typedef struct _GstBuffer GstBuffer;
typedef struct _GstStructure GstStructure;
typedef struct _GstAppSink GstAppSink;
typedef struct _GstElementFactory GstElementFactory;
typedef struct _GstMemory GstMemory;

typedef struct _GError {
    unsigned int domain;
    int code;
    char* message;
} GError;

typedef int gboolean;
typedef int gint;
typedef unsigned int guint;
typedef char gchar;
typedef unsigned long gsize;
typedef unsigned long long GstClockTime;

typedef struct {
    GstMemory* memory;
    int flags;            // GstMapFlags
    unsigned char* data;
    gsize size;
    gsize maxsize;
    void* _gst_reserved[4];
} GstMapInfo;

enum GstState {
    GST_STATE_VOID_PENDING = 0,
    GST_STATE_NULL = 1,
    GST_STATE_READY = 2,
    GST_STATE_PAUSED = 3,
    GST_STATE_PLAYING = 4
};

enum GstStateChangeReturn {
    GST_STATE_CHANGE_FAILURE = 0,
    GST_STATE_CHANGE_SUCCESS = 1,
    GST_STATE_CHANGE_ASYNC = 2,
    GST_STATE_CHANGE_NO_PREROLL = 3
};

enum GstMessageType {
    GST_MESSAGE_EOS = (1 << 0),
    GST_MESSAGE_ERROR = (1 << 1),
    GST_MESSAGE_WARNING = (1 << 2),
    GST_MESSAGE_INFO = (1 << 3),
    GST_MESSAGE_STATE_CHANGED = (1 << 6)
};

enum GstMapFlags {
    GST_MAP_READ = (1 << 0),
    GST_MAP_WRITE = (1 << 1)
};

void gst_init(int* argc, char*** argv);
GstElement* gst_parse_launch(const char* pipeline_description, GError** error);
GstElementFactory* gst_element_factory_find(const char* name);
GstStateChangeReturn gst_element_set_state(GstElement* element, GstState state);
GstStateChangeReturn gst_element_get_state(GstElement* element, GstState* state,
                                           GstState* pending, GstClockTime timeout);
GstBus* gst_element_get_bus(GstElement* element);
GstMessage* gst_bus_timed_pop_filtered(GstBus* bus, GstClockTime timeout,
                                       guint types);
void gst_bus_set_flushing(GstBus* bus, gboolean flushing);
GstElement* gst_bin_get_by_name(GstBin* bin, const char* name);
GstSample* gst_app_sink_try_pull_sample(GstAppSink* appsink, GstClockTime timeout);
gboolean gst_app_sink_is_eos(GstAppSink* appsink);
GstCaps* gst_sample_get_caps(GstSample* sample);
GstBuffer* gst_sample_get_buffer(GstSample* sample);
void gst_sample_unref(GstSample* sample);
guint gst_caps_get_size(const GstCaps* caps);
GstStructure* gst_caps_get_structure(const GstCaps* caps, guint index);
gboolean gst_structure_get_int(const GstStructure* structure, const char* fieldname,
                               gint* value);
const gchar* gst_structure_get_string(const GstStructure* structure,
                                      const char* fieldname);
gboolean gst_buffer_map(GstBuffer* buffer, GstMapInfo* info, int flags);
void gst_buffer_unmap(GstBuffer* buffer, GstMapInfo* info);
void gst_message_parse_error(GstMessage* message, GError** gerror, gchar** debug);
void gst_message_unref(GstMessage* message);
void gst_object_unref(void* object);
void g_error_free(GError* error);
void g_free(void* mem);

} // extern "C"
