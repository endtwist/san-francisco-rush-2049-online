/* render2/src/r2_shaders.c — the WGSL sources (render2/shaders/, one string per file), embedded at compile time (C23 #embed) */
#include "r2_internal.h"

static const char common_source[] = {
#embed "../shaders/common.wgsl"
, 0 };
const char *const r2_wgsl_common = common_source;

static const char clusters_source[] = {
#embed "../shaders/clusters.wgsl"
, 0 };
const char *const r2_wgsl_clusters = clusters_source;

static const char scene_source[] = {
#embed "../shaders/scene.wgsl"
, 0 };
const char *const r2_wgsl_scene = scene_source;

static const char mip_source[] = {
#embed "../shaders/mip.wgsl"
, 0 };
const char *const r2_wgsl_mip = mip_source;

static const char cluster_source[] = {
#embed "../shaders/cluster.wgsl"
, 0 };
const char *const r2_wgsl_cluster = cluster_source;

static const char ao_source[] = {
#embed "../shaders/ao.wgsl"
, 0 };
const char *const r2_wgsl_ao = ao_source;

static const char reflect_source[] = {
#embed "../shaders/reflect.wgsl"
, 0 };
const char *const r2_wgsl_reflect = reflect_source;

static const char fog_source[] = {
#embed "../shaders/fog.wgsl"
, 0 };
const char *const r2_wgsl_fog = fog_source;

static const char fog_inject_source[] = {
#embed "../shaders/fog_inject.wgsl"
, 0 };
const char *const r2_wgsl_fog_inject = fog_inject_source;

static const char fog_integrate_source[] = {
#embed "../shaders/fog_integrate.wgsl"
, 0 };
const char *const r2_wgsl_fog_integrate = fog_integrate_source;

static const char composite_source[] = {
#embed "../shaders/composite.wgsl"
, 0 };
const char *const r2_wgsl_composite = composite_source;

static const char taa_source[] = {
#embed "../shaders/taa.wgsl"
, 0 };
const char *const r2_wgsl_taa = taa_source;

static const char bloom_source[] = {
#embed "../shaders/bloom.wgsl"
, 0 };
const char *const r2_wgsl_bloom = bloom_source;

static const char tonemap_source[] = {
#embed "../shaders/tonemap.wgsl"
, 0 };
const char *const r2_wgsl_tonemap = tonemap_source;

static const char probe_source[] = {
#embed "../shaders/probe.wgsl"
, 0 };
const char *const r2_wgsl_probe = probe_source;

static const char probe_brdf_source[] = {
#embed "../shaders/probe_brdf.wgsl"
, 0 };
const char *const r2_wgsl_probe_brdf = probe_brdf_source;

static const char probe_prefilter_source[] = {
#embed "../shaders/probe_prefilter.wgsl"
, 0 };
const char *const r2_wgsl_probe_prefilter = probe_prefilter_source;

static const char probe_sky_source[] = {
#embed "../shaders/probe_sky.wgsl"
, 0 };
const char *const r2_wgsl_probe_sky = probe_sky_source;

static const char light_shadow_source[] = {
#embed "../shaders/light_shadow.wgsl"
, 0 };
const char *const r2_wgsl_light_shadow = light_shadow_source;

static const char probe_face_source[] = {
#embed "../shaders/probe_face.wgsl"
, 0 };
const char *const r2_wgsl_probe_face = probe_face_source;

static const char reflect_resolve_source[] = {
#embed "../shaders/reflect_resolve.wgsl"
, 0 };
const char *const r2_wgsl_reflect_resolve = reflect_resolve_source;
