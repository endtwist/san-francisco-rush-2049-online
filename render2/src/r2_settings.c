/* render2/src/r2_settings.c — the renderer's named tuning values (render2_set / render2_get) and their defaults.
 * The defaults reproduce the Blender stills: Blender's exposure (+1.2 EV), Cycles' light units, no global wetness (the roads are wet
 * by their own roughness maps), the stills' fog at its exported density. */
#include "r2_internal.h"

#include <stddef.h>
#include <string.h>

typedef struct { const char *name; size_t offset; } Setting;

#define SETTING(n, field) { n, offsetof(R2Renderer, field) }
static const Setting settings[] = {
    SETTING("exposure_ev", exposureEv), SETTING("gi", giScale), SETTING("emissive", emissiveScale), SETTING("fog", fogDensity),
    SETTING("fog_sky", fogSkyShare), SETTING("bloom", bloomIntensity), SETTING("bloom_threshold", bloomThreshold), SETTING("bloom_add", bloomAdd), SETTING("specular", specularIntensity),
    SETTING("probe_diffuse", probeDiffuse), SETTING("light_radius", lightRadius), SETTING("wetness", wetness), SETTING("taa", taaBlend),
    SETTING("ssr_roughness", ssrMaxRoughness), SETTING("light_threshold", lightThreshold), SETTING("contrast", contrast),
    SETTING("saturation", saturation), SETTING("moon", moonScale), SETTING("sky", skyScale), SETTING("lights", lightScale),
    SETTING("ao_radius", aoRadius), SETTING("ao_strength", aoStrength), SETTING("reflection_resolve", reflectionResolve), SETTING("track_light", trackLight), SETTING("road_wet", roadWet), SETTING("track_glow", trackGlow), SETTING("track_lights", trackLights), SETTING("track_lights_near", trackLightsNear), SETTING("car_fill", carFill), SETTING("tail_cards", tailCards), SETTING("car_conform", carConform), SETTING("contact_shadow", contactShadow), SETTING("contact_settle", contactSettle), SETTING("contact_tilt", contactTilt), SETTING("contact_tilt_ease", contactTiltEase), SETTING("contact_lift", contactLift), SETTING("contact_travel_up", contactTravelUp), SETTING("contact_travel_down", contactTravelDown), SETTING("contact_travel_rate", contactTravelRate), SETTING("contact_travel_rate_ground", contactTravelRateGround), SETTING("contact_reach", contactReach), SETTING("raw_output", rawOutput), SETTING("street_fill", streetFill), SETTING("area_light_radius", areaLightRadius),
};

void r2_settings_defaults(R2Renderer *r)
{
    r->exposureEv = 1.2f;
    r->giScale = 1.0f;
    r->emissiveScale = 1.0f;
    r->fogDensity = 1.0f;
    r->fogSkyShare = 0.25f;     /* the open sky seen from the street canyon: most of the sky is behind the buildings */
    r->bloomIntensity = 0.04f;
    r->bloomThreshold = -1.0f;   /* (no threshold: the energy-conserving mix) */
    r->bloomAdd = 0.0f;
    r->specularIntensity = 1.0f;
    r->probeDiffuse = 1.0f;
    r->lightRadius = 0.25f;
    r->wetness = 0.0f;
    r->taaBlend = 0.9f;
    r->ssrMaxRoughness = 0.55f;
    r->lightThreshold = 0.012f;   /* W/m2 where a light's range ends: measured against the stills, no visible change from 0.004 and a third of the light work */
    r->contrast = 1.0f;
    r->saturation = 1.0f;
    r->moonScale = 1.0f;
    r->skyScale = 1.0f;
    r->lightScale = 1.0f;
    r->aoRadius = 0.6f;
    r->aoStrength = 1.0f;
    r->reflectionResolve = 1.0f;   /* the reflections' temporal resolve (reflect_resolve.wgsl); 0: each frame's own rays (A/B) */
    r->trackLight = 1.0f;          /* the game's track: its baked shade as its own light (r2_track.c) */
    r->trackLights = 40.0f;        /* the track's lamp glows as point lights (render2_track_lights: 30 W/sr each at 1); 0: none */
    r->trackLightsNear = 0.0f;     /* a track lamp light within this many metres of one of the scene's own lights is left out (the scene's lamp is that lamp); 0: all kept */
    r->trackGlow = 4.0f;           /* the game's emissive textures (windows, signs, neon; hle_material.c): their texels' own light, HDR */
    r->roadWet = 1.0f;             /* the game's road wet (scene.wgsl: level, grey, dark texels get a low roughness); 0: dry */
    r->contactSettle = 1.0f;       /* the cars down by the game's wheel offset onto the road (r2_contact_settle); 0 off */
    r->contactTilt = 20.0f;        /* a car's body tilted onto its settled wheels by at most this many degrees over the game's own (r2_contact_settle) */
    r->contactTiltEase = 4.0f;     /* the body as drawn eases onto its new tilt over about this many frames (60 a second; 90 % there), unless a wheel on the ground needs it sooner */
    r->contactLift = 0.06f;        /* a body lifted more than this (metres) over its fit, its wheels' travel used up, takes its tilt sooner instead */
    r->contactTravelUp = 0.08f;    /* each wheel's travel against its body (metres): up into the arch, */
    r->contactTravelDown = 0.12f;  /* down out of it, */
    r->contactTravelRate = 0.03f; /* and down at most this far a frame (in the air; up into the arch at once on the ground), */
    r->contactTravelRateGround = 0.06f;   /* on the ground, following its road down, at most this far */
    r->contactReach = 0.25f;       /* a wheel stands on no surface more than this over the game's road under it (scenery in its way; the game's own smoke) */
    r->contactShadow = 0.8f;       /* the tyres' contact shadows' darkness at the patch (r2_contact.c, scene.wgsl contact_occlusion); 0 off */
    r->rawOutput = 0.0f;
    r->streetFill = 0.0f;
    r->areaLightRadius = 0.0f;   /* (0: light_radius) */
    r->carFill = 1.2f;             /* the cars' fill: the game's look lights its cars well above the night street (their colours read) */
}

int render2_set(R2Renderer *r, const char *name, float value)
{
    for (size_t i = 0; i < sizeof settings / sizeof settings[0]; i++)
        if (!strcmp(settings[i].name, name)) {
            *(float *)((char *)r + settings[i].offset) = value;
            if (!strcmp(name, "lights") || !strcmp(name, "light_radius") || !strcmp(name, "light_threshold") || !strcmp(name, "area_light_radius")) r2_build_lights(r);
            r->historyValid = 0;
            return 1;
        }
    return 0;
}

float render2_get(const R2Renderer *r, const char *name)
{
    for (size_t i = 0; i < sizeof settings / sizeof settings[0]; i++)
        if (!strcmp(settings[i].name, name)) return *(const float *)((const char *)r + settings[i].offset);
    return 0;
}
