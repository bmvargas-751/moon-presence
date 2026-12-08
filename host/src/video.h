// Cambio de búfer en pantalla (video.cpp).
#pragma once
#include "common.h"
void video_flip_pending();              // hay un cambio en camino
void video_flip(int index, i64 arg);    // la GPU ha llegado a él: se muestra en el próximo refresco
u64 video_flip_count();
void gpu_report();
void gpu_sources_install();           // --gpu-sources: antes de sellar los ganchos
void gpu_sources_report(double frames);
void cg2_install();  // cg2.cpp
void cg2_report(double frames);
void dump_steps();  // steps.cpp
