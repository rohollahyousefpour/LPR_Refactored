// The low-delay setting is applied to a decoder that has it and leaves every other element alone.
#include "lpr/capture/GStreamerCaptureSource.h"
#include "../lpr_check.hpp"

#include <iostream>

int main() {
    lpr::GStreamerCaptureSource source;   // sets the plugin path and starts GStreamer

    GstElement* other = gst_element_factory_make("identity", nullptr);
    LPR_CHECK(other != nullptr);
    if (other) { LPR_CHECK(!lpr::setLowDelayOutput(other)); gst_object_unref(other); }

    GstElement* decoder = gst_element_factory_make("d3d11h264dec", nullptr);
    if (decoder) {
        LPR_CHECK(lpr::setLowDelayOutput(decoder));
        gchar* value = nullptr;
        GValue v = G_VALUE_INIT;
        g_value_init(&v, g_object_class_find_property(G_OBJECT_GET_CLASS(decoder), "compliance")->value_type);
        g_object_get_property(G_OBJECT(decoder), "compliance", &v);
        value = gst_value_serialize(&v);
        LPR_CHECK(std::string(value ? value : "") == "flexible");
        g_free(value);
        g_value_unset(&v);
        gst_object_unref(decoder);
    } else {
        std::cout << "no hardware H.264 decoder on this machine; that part is skipped\n";
    }

    if (LPR_TEST_RESULT() == 0) std::cout << "decoder_low_delay: OK\n";
    return LPR_TEST_RESULT();
}
