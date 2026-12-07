/* GPL-3.0. Bindings supplied by pinned AP linker map (NTSC 24p + PAL 25p). */
#include "movie_format.h"
#include "native_backend.h"
extern void native_format_set(uint32_t);
extern void native_frame_set(void *, uint32_t);
extern void native_quality_set(void *, uint32_t);

/* { xavc_s_4k=7, frame_rate_24p=4, quality_24p_100m_422_10=16, frame_rate_25p=3, quality_25p_140m_422_10=14 } */
const og_native_values og_a7m4_values = { 7u, 4u, 16u, 3u, 14u };

void og_native_write_parameters(const og_movie_config *target)
{
    native_format_set(target->format);
    native_frame_set(0, target->frame_rate);
    native_quality_set(0, target->quality);
}
