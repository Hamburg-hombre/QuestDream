#pragma once
#include <jni.h>
// Level-card scanning with the headset cameras. Call qcam_update() once per frame on the GL thread.
void qcam_update(JNIEnv* env, jobject context);
// Latest camera picture (8-bit grey, w*h) while a scan is running; false when there is nothing to show.
// *fresh is set when the picture changed since the last call.
bool qcam_preview(const unsigned char** gray, int* w, int* h, bool* fresh);
