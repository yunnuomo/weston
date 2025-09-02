/*
 * Copyright © 2025 Collabora, Ltd.
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial
 * portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NONINFRINGEMENT.  IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS
 * BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
 * ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "config.h"

#include "color-properties.h"
#include "drm-internal.h"
#include "shared/string-helpers.h"
#include "shared/weston-assert.h"
#include "shared/xalloc.h"

static void
drm_colorop_3x1d_lut_destroy(struct drm_colorop_3x1d_lut *lut)
{
	wl_list_remove(&lut->destroy_listener.link);
	wl_list_remove(&lut->link);
	drmModeDestroyPropertyBlob(lut->device->drm.fd, lut->blob_id);
	free(lut);
}

static void
drm_colorop_3x1d_lut_destroy_handler(struct wl_listener *l, void *data)
{
	struct drm_colorop_3x1d_lut *lut;

	lut = wl_container_of(l, lut, destroy_listener);
	assert(lut->xform == data);

	drm_colorop_3x1d_lut_destroy(lut);
}

/**
 * Search for a 3x1D LUT colorop in a DRM device.
 *
 * \param device The DRM device in which we want to look for the colorop.
 * \param xform The xform from which the LUT comes from.
 * \param origin What color object originated the 3x1D LUT.
 * \param representation The DRM 3x1D LUT representation (U32 or U16).
 * \param lut_len How many taps each of the 1D LUT has.
 */
struct drm_colorop_3x1d_lut *
drm_colorop_3x1d_lut_search(struct drm_device *device,
			    struct weston_color_transform *xform,
			    enum drm_colorop_3x1d_lut_origin origin,
			    enum drm_colorop_3x1d_lut_representation representation,
			    uint32_t lut_len)
{
	struct drm_colorop_3x1d_lut *lut;

	wl_list_for_each(lut, &device->drm_colorop_3x1d_lut_list, link)
		if (lut->xform == xform && lut->origin == origin &&
		    lut->lut_len == lut_len && lut->representation == representation)
			return lut;

	return NULL;
}

/**
 * Create a 3x1D LUT colorop.
 *
 * A Weston colorop is an object associated to a color object from struct
 * weston_color_transform (or the xform itself, when it gets decomposed to
 * shaper + 3D LUT) and that can be used to program KMS color operations.
 *
 * \param device The DRM device in which this colorop is stored.
 * \param xform The xform from which the LUT comes from. The colorop matches its
 * lifetime.
 * \param origin What color object originated the 3x1D LUT.
 * \param representation The DRM 3x1D LUT representation (U32 or U16).
 * \param cm_lut The 3x1D LUT from which the colorop will be created.
 * \param lut_len The number of taps for each of the 1D LUT.
 * \return The 3x1D LUT colorop.
 */
struct drm_colorop_3x1d_lut *
drm_colorop_3x1d_lut_create(struct drm_device *device,
			    struct weston_color_transform *xform,
			    enum drm_colorop_3x1d_lut_origin origin,
			    enum drm_colorop_3x1d_lut_representation representation,
			    const struct weston_vec3f *cm_lut, uint32_t lut_len)
{
	struct drm_backend *b = device->backend;
	struct weston_compositor *compositor = b->compositor;
	struct drm_colorop_3x1d_lut *lut;
	uint32_t blob_id;
	unsigned int i;
	int ret;

	if (representation == DRM_COLOROP_3X1D_LUT_REPRESENTATION_U16) {
		struct drm_color_lut *drm_lut =
			xzalloc(lut_len * sizeof(*drm_lut));

		for (i = 0; i < lut_len; i++) {
			drm_lut[i].red   = cm_lut[i].r * UINT16_MAX;
			drm_lut[i].green = cm_lut[i].g * UINT16_MAX;
			drm_lut[i].blue  = cm_lut[i].b * UINT16_MAX;
		}
		ret = drmModeCreatePropertyBlob(device->drm.fd, drm_lut, lut_len * sizeof(*drm_lut),
						&blob_id);
		free(drm_lut);
	} else if (representation == DRM_COLOROP_3X1D_LUT_REPRESENTATION_U32) {
#ifndef DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE
		return NULL;
#else /* DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE */
		struct drm_color_lut32 *drm_lut =
			xzalloc(lut_len * sizeof(*drm_lut));

		for (i = 0; i < lut_len; i++) {
			/* UINT32_MAX exceeds the 24-bit integer precision of
			 * floats and could be rounded incorrectly if multiplied
			 * in float. */
			drm_lut[i].red   = (double) cm_lut[i].r * UINT32_MAX;
			drm_lut[i].green = (double) cm_lut[i].g * UINT32_MAX;
			drm_lut[i].blue  = (double) cm_lut[i].b * UINT32_MAX;
		}
		ret = drmModeCreatePropertyBlob(device->drm.fd, drm_lut, lut_len * sizeof(*drm_lut),
						&blob_id);
		free(drm_lut);
#endif /* DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE */
	} else {
		weston_assert_not_reached(compositor, "unknown LUT representation");
	}

	if (ret < 0) {
		drm_debug(b, "[colorop] failed to create blob for colorop 3x1D LUT\n");
		return NULL;
	}

	lut = xzalloc(sizeof(*lut));

	lut->device = device;
	lut->xform = xform;
	lut->origin = origin;
	lut->representation = representation;
	lut->lut_len = lut_len;
	lut->blob_id = blob_id;

	wl_list_insert(&device->drm_colorop_3x1d_lut_list, &lut->link);

	lut->destroy_listener.notify = drm_colorop_3x1d_lut_destroy_handler;
	wl_signal_add(&lut->xform->destroy_signal, &lut->destroy_listener);

	return lut;
}

#ifndef DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE

void
drm_plane_populate_color_pipelines(struct drm_plane *plane,
				   drmModeObjectPropertiesPtr plane_props)
{
}

void
drm_plane_release_color_pipelines(struct drm_plane *plane)
{
}

#else /* DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE */

static void
drm_colorop_destroy(struct drm_colorop *colorop)
{
	wl_list_remove(&colorop->link);
	drm_property_info_free(colorop->props, WDRM_COLOROP__COUNT);

	free(colorop);
}

static struct drm_colorop *
drm_colorop_create(struct drm_color_pipeline *pipeline, uint32_t colorop_id,
		   uint32_t *next_colorop_id)
{
	struct drm_device *device = pipeline->plane->device;
	drmModeObjectPropertiesPtr props_drm;
	struct drm_colorop *colorop;

	*next_colorop_id = 0;

	props_drm = drmModeObjectGetProperties(device->drm.fd, colorop_id,
					       DRM_MODE_OBJECT_COLOROP);
	if (!props_drm)
		return NULL;

	colorop = xzalloc(sizeof(*colorop));

	wl_list_insert(pipeline->colorop_list.prev, &colorop->link);

	colorop->id = colorop_id;
	colorop->pipeline = pipeline;

	drm_property_info_populate(device, colorop_props, colorop->props,
				   WDRM_COLOROP__COUNT, props_drm);

	colorop->type = drm_property_get_value(&colorop->props[WDRM_COLOROP_TYPE],
					       props_drm, WDRM_COLOROP_TYPE__COUNT);
	if (colorop->type == WDRM_COLOROP_TYPE__COUNT) {
		drm_colorop_destroy(colorop);
		drmModeFreeObjectProperties(props_drm);
		return NULL;
	}

	colorop->size = drm_property_get_value(&colorop->props[WDRM_COLOROP_SIZE],
					       props_drm, 0);
	if (colorop->size == 0 && (colorop->type == WDRM_COLOROP_TYPE_1D_LUT ||
				   colorop->type == WDRM_COLOROP_TYPE_3D_LUT)) {
		drm_colorop_destroy(colorop);
		drmModeFreeObjectProperties(props_drm);
		return NULL;
	}

	colorop->can_bypass = (colorop->props[WDRM_COLOROP_BYPASS].prop_id != 0);

	*next_colorop_id =
		drm_property_get_value(&colorop->props[WDRM_COLOROP_NEXT],
				       props_drm, 0);

	drmModeFreeObjectProperties(props_drm);

	return colorop;
}

static char *
drm_color_pipeline_to_str(struct drm_color_pipeline *pipeline)
{
	struct drm_colorop *colorop;
	struct drm_property_info *curve_props;
	const char *type;
	FILE *fp;
	char *str;
	size_t size;
	const char *sep = "	";
	unsigned int i;

	fp = open_memstream(&str, &size);
	abort_oom_if_null(fp);

	fprintf(fp, "[colorop] color pipeline %u (owned by plane %p):\n",
		    pipeline->id, pipeline->plane);

	wl_list_for_each(colorop, &pipeline->colorop_list, link) {
		type = colorop->props[WDRM_COLOROP_TYPE].enum_values[colorop->type].name;

		fprintf(fp, "%s[colorop] id %u, type %s, can bypass? %s",
			    sep, colorop->id, type, yesno(colorop->can_bypass));

		if (colorop->type == WDRM_COLOROP_TYPE_1D_CURVE) {
			curve_props = &colorop->props[WDRM_COLOROP_CURVE_1D];
			for (i = 0; i < curve_props->num_enum_values; i++) {
				if (curve_props->enum_values[i].valid)
					fprintf(fp, " [%s]",
						    curve_props->enum_values[i].name);
			}
		}

		fprintf(fp, "\n");
	}

	fclose(fp);
	return str;
}

/**
 * Populates the color pipelines of a DRM plane.
 *
 * This does nothing if the driver does not support color pipelines.
 *
 * @param plane The DRM plane whose pipelines this populates.
 * @param plane_props The DRM plane's props.
 */
void
drm_plane_populate_color_pipelines(struct drm_plane *plane,
				   drmModeObjectPropertiesPtr plane_props)
{
	struct drm_device *device = plane->device;
	struct drm_backend *b = device->backend;
	drmModePropertyRes *color_pipeline_props;
	char *str;
	uint32_t pipeline_i;
	unsigned int i;

	for (i = 0; i < plane_props->count_props; i++) {
		color_pipeline_props = drmModeGetProperty(device->drm.fd,
							  plane_props->props[i]);
		if (!color_pipeline_props)
			continue;

		if (strcmp(color_pipeline_props->name, "COLOR_PIPELINE") != 0) {
			drmModeFreeProperty(color_pipeline_props);
			continue;
		}

		break;
	}

	if (i == plane_props->count_props)
		return;

	plane->num_color_pipelines = 0;
	for (i = 0; (int)i < color_pipeline_props->count_enums; i++) {
		if (color_pipeline_props->enums[i].value != 0)
			plane->num_color_pipelines++;
	}
	plane->pipelines = xzalloc(plane->num_color_pipelines *
				   sizeof(*plane->pipelines));
	plane->pipeline_props_id = color_pipeline_props->prop_id;

	/* Populate pipelines. */
	pipeline_i = 0;
	for (i = 0; (int)i < color_pipeline_props->count_enums; i++) {
		struct drm_color_pipeline *pipeline;
		struct drm_colorop *colorop;
		uint32_t colorop_id, next_colorop_id;

		/* First colorop. */
		colorop_id = color_pipeline_props->enums[i].value;
		if (colorop_id == 0)
			continue;

		pipeline = &plane->pipelines[pipeline_i++];

		pipeline->plane = plane;
		wl_list_init(&pipeline->colorop_list);

		/* Id of the pipeline is the same of its first colorop. */
		pipeline->id = colorop_id;

		while (colorop_id != 0) {
			colorop = drm_colorop_create(pipeline, colorop_id, &next_colorop_id);
			if (!colorop) {
				drm_debug(b, "[colorop] failed to create colorop for id %u, destroying color pipelines for plane %u\n",
					     colorop_id, plane->plane_id);
				drm_plane_release_color_pipelines(plane);
				goto out;
			}
			colorop_id = next_colorop_id;
		}

		if (!wl_list_empty(&pipeline->colorop_list)) {
			str = drm_color_pipeline_to_str(pipeline);
			drm_debug(b, "%s", str);
			free(str);
		}
	}
	weston_assert_u32_eq(b->compositor,
			     plane->num_color_pipelines, pipeline_i);

out:
	drmModeFreeProperty(color_pipeline_props);
}

/**
 * Release the color pipelines of a drm plane.
 *
 * @param plane The drm plane whose pipelines should be released.
 */
void
drm_plane_release_color_pipelines(struct drm_plane *plane)
{
	struct drm_color_pipeline *pipeline;
	struct drm_colorop *colorop, *tmp;
	unsigned int i;

	for (i = 0; i < plane->num_color_pipelines; i++) {
		pipeline = &plane->pipelines[i];
		wl_list_for_each_safe(colorop, tmp, &pipeline->colorop_list, link)
			drm_colorop_destroy(colorop);
	}

	plane->num_color_pipelines = 0;
	free(plane->pipelines);
	plane->pipelines = NULL;
}

#endif /* DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE  */
