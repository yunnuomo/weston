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

#include <libweston/linalg-types.h>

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

void
drm_color_pipeline_state_destroy(struct drm_color_pipeline_state *state)
{
}

struct drm_color_pipeline_state *
drm_color_pipeline_state_from_xform(struct drm_plane *plane,
				    struct weston_color_transform *xform,
				    const char *indent)
{
	return NULL;
}

enum wdrm_colorop_curve_1d
weston_tf_to_colorop_curve(const struct weston_color_tf_info *tf_info,
			   enum weston_tf_direction tf_direction)
{
	return WDRM_COLOROP_CURVE_1D__COUNT;
}

#else /* DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE */

enum allow_lower_curve_policy {
	NOT_ALLOW_LOWER_CURVE = false,
	YES_ALLOW_LOWER_CURVE = true,
};

static const char *
allow_lower_curve_policy_str(enum allow_lower_curve_policy policy)
{
	switch (policy) {
	case NOT_ALLOW_LOWER_CURVE:
		return "not allow lower curve";
	case YES_ALLOW_LOWER_CURVE:
		return "allow lower curve";
	}
	return "???";
}

static struct drm_colorop_3x1d_lut *
drm_colorop_3x1d_lut_from_curve(struct drm_device *device,
				struct weston_color_transform *xform,
				enum weston_color_curve_step step,
				uint32_t lut_len)
{
	struct weston_compositor *compositor = xform->cm->compositor;
	struct drm_backend *b = device->backend;
	struct drm_colorop_3x1d_lut *colorop_lut;
	enum drm_colorop_3x1d_lut_origin origin;
	char *err_msg;
	struct weston_vec3f *cm_lut;

	origin = (step == WESTON_COLOR_CURVE_STEP_PRE) ?
		DRM_COLOROP_3X1D_LUT_ORIGIN_PRE_CURVE :
		DRM_COLOROP_3X1D_LUT_ORIGIN_POST_CURVE;

	/* No need to create, 3x1D LUT colorop already exists. */
	colorop_lut = drm_colorop_3x1d_lut_search(device, xform, origin,
						  DRM_COLOROP_3X1D_LUT_REPRESENTATION_U32,
						  lut_len);
	if (colorop_lut)
		return colorop_lut;

	cm_lut = weston_color_curve_to_3x1D_LUT(compositor, xform, step,
						WESTON_COLOR_PRECISION_CARELESS,
						lut_len, &err_msg);
	if (!cm_lut) {
		drm_debug(b, "[colorop] failed to create colorop 3x1D from curve: %s\n",
			     err_msg);
		free(err_msg);
		return NULL;
	}

	colorop_lut =
		drm_colorop_3x1d_lut_create(device, xform, origin,
					    DRM_COLOROP_3X1D_LUT_REPRESENTATION_U32,
					    cm_lut, lut_len);
	free(cm_lut);
	if (!colorop_lut) {
		drm_debug(b, "[colorop] failed to create colorop 3x1D from curve\n");
		return NULL;
	}

	return colorop_lut;
}

static void
drm_colorop_3d_lut_destroy(struct drm_colorop_3d_lut *lut)
{
	wl_list_remove(&lut->destroy_listener.link);
	wl_list_remove(&lut->link);
	drmModeDestroyPropertyBlob(lut->device->drm.fd, lut->blob_id);
	free(lut);
}

static void
drm_colorop_3d_lut_destroy_handler(struct wl_listener *l, void *data)
{
	struct drm_colorop_3d_lut *lut;

	lut = wl_container_of(l, lut, destroy_listener);
	assert(lut->xform == data);

	drm_colorop_3d_lut_destroy(lut);
}

static struct drm_colorop_3d_lut *
drm_colorop_3d_lut_create(struct drm_device *device,
			  struct weston_color_transform *xform,
			  struct weston_vec3f *cm_lut, uint32_t lut_len)
{
	struct drm_backend *b = device->backend;
	struct drm_colorop_3d_lut *lut;
	struct drm_color_lut32 *drm_lut;
	uint32_t blob_id;
	unsigned int index_r, index_g, index_b, index, index_cm;
	int ret;

	drm_lut = xzalloc(lut_len * lut_len * lut_len * sizeof(*drm_lut));

	/**
	 * Kernel uAPI doc states that the KMS 3D LUT indexes are traversed in
	 * RGB order (B index growing first, then G and lastly R). But our 3D
	 * LUT created in build_3d_lut() is traversed in BGR order (R growing
	 * first, and so on). So that requires this index mapping from us here.
	 */
	for (index_b = 0; index_b < lut_len; index_b++) {
		for (index_g = 0; index_g < lut_len; index_g++) {
			for (index_r = 0; index_r < lut_len; index_r++) {
				index_cm = index_r + lut_len * (index_g + lut_len * index_b);
				index    = index_b + lut_len * (index_g + lut_len * index_r);
				/* UINT32_MAX exceeds the 24-bit integer precision of
				 * floats and could be rounded incorrectly if multiplied
				 * in float. */
				drm_lut[index].red   = (double) cm_lut[index_cm].r * UINT32_MAX;
				drm_lut[index].green = (double) cm_lut[index_cm].g * UINT32_MAX;
				drm_lut[index].blue  = (double) cm_lut[index_cm].b * UINT32_MAX;
			}
		}
	}

	ret = drmModeCreatePropertyBlob(device->drm.fd, drm_lut,
					lut_len * lut_len * lut_len * sizeof(*drm_lut),
					&blob_id);
	free(drm_lut);

	if (ret < 0) {
		drm_debug(b, "[colorop] failed to create blob for colorop 3D LUT\n");
		return NULL;
	}

	lut = xzalloc(sizeof(*lut));

	lut->device = device;
	lut->xform = xform;
	lut->lut_len = lut_len;
	lut->blob_id = blob_id;

	wl_list_insert(&device->drm_colorop_3d_lut_list, &lut->link);

	lut->destroy_listener.notify = drm_colorop_3d_lut_destroy_handler;
	wl_signal_add(&xform->destroy_signal, &lut->destroy_listener);

	return lut;
}

static struct drm_colorop_3d_lut *
drm_colorop_3d_lut_search(struct drm_device *device,
			  struct weston_color_transform *xform, uint32_t lut_len)
{
	struct drm_colorop_3d_lut *lut;

	wl_list_for_each(lut, &device->drm_colorop_3d_lut_list, link)
		if (lut->xform == xform && lut->lut_len == lut_len)
			return lut;

	return NULL;
}

static bool
drm_colorop_3x1d_lut_and_3d_lut_from_xform(struct drm_device *device,
					   struct weston_color_transform *xform,
					   uint32_t len_3x1d_lut, uint32_t len_3d_lut,
					   struct drm_colorop_3x1d_lut **colorop_3x1d_lut_out,
					   struct drm_colorop_3d_lut **colorop_3d_lut_out)
{
	struct weston_vec3f *cm_lut_3x1d = NULL;
	struct weston_vec3f *cm_lut_3d = NULL;
	struct drm_colorop_3x1d_lut *colorop_3x1d_lut = NULL;
	struct drm_colorop_3d_lut *colorop_3d_lut = NULL;
	bool lut_3x1d_cached = false;
	bool lut_3d_cached = false;
	bool ret = true;

	colorop_3x1d_lut = drm_colorop_3x1d_lut_search(device, xform,
						       DRM_COLOROP_3X1D_LUT_ORIGIN_XFORM,
						       DRM_COLOROP_3X1D_LUT_REPRESENTATION_U32,
						       len_3x1d_lut);
	lut_3x1d_cached = !!colorop_3x1d_lut;

	colorop_3d_lut = drm_colorop_3d_lut_search(device, xform, len_3d_lut);
	lut_3d_cached = !!colorop_3d_lut;

	/* Both color shaper and 3D LUT already cached. */
	if (lut_3x1d_cached && lut_3d_cached)
		goto out;

	/* Get shaper + 3D LUT from xform. */
	cm_lut_3x1d = xzalloc(len_3x1d_lut * sizeof(*cm_lut_3x1d));
	cm_lut_3d = xzalloc(len_3d_lut * len_3d_lut * len_3d_lut * sizeof(*cm_lut_3d));
	if (!xform->to_shaper_plus_3dlut(xform, len_3x1d_lut, cm_lut_3x1d, len_3d_lut, cm_lut_3d)) {
		ret = false;
		goto out;
	}

	if (!lut_3x1d_cached) {
		colorop_3x1d_lut =
			drm_colorop_3x1d_lut_create(device, xform,
						    DRM_COLOROP_3X1D_LUT_ORIGIN_XFORM,
						    DRM_COLOROP_3X1D_LUT_REPRESENTATION_U32,
						    cm_lut_3x1d, len_3x1d_lut);
		if (!colorop_3x1d_lut) {
			ret = false;
			goto out;
		}
	}

	if (!lut_3d_cached) {
		colorop_3d_lut = drm_colorop_3d_lut_create(device, xform,
							   cm_lut_3d, len_3d_lut);
		if (!colorop_3d_lut) {
			if (!lut_3x1d_cached)
				drm_colorop_3x1d_lut_destroy(colorop_3x1d_lut);
			ret = false;
			goto out;
		}
	}

out:
	free(cm_lut_3x1d);
	free(cm_lut_3d);

	if (ret) {
		*colorop_3x1d_lut_out = colorop_3x1d_lut;
		*colorop_3d_lut_out = colorop_3d_lut;
	}

	return ret;
}

static void
drm_colorop_matrix_destroy(struct drm_colorop_matrix *mat)
{
	wl_list_remove(&mat->destroy_listener.link);
	wl_list_remove(&mat->link);
	drmModeDestroyPropertyBlob(mat->device->drm.fd, mat->blob_id);
	free(mat);
}

static void
drm_colorop_matrix_destroy_handler(struct wl_listener *l, void *data)
{
	struct drm_colorop_matrix *mat =
		wl_container_of(l, mat, destroy_listener);

	drm_colorop_matrix_destroy(mat);
}

static struct drm_colorop_matrix *
drm_colorop_matrix_search(struct drm_device *device,
			  struct weston_color_transform *xform)
{
	struct drm_colorop_matrix *mat;

	wl_list_for_each(mat, &device->drm_colorop_matrix_list, link)
		if (mat->xform == xform)
			return mat;

	return NULL;
}

/**
 * Float to S31.32 sign-magnitude representation.
 */
static uint64_t
float_to_s31_32_sign_magnitude(float val)
{
	uint64_t ret;

	if (val < 0) {
		ret = (uint64_t) (-val * (1ULL << 32));
		ret |= 1ULL << 63;
	} else {
		ret = (uint64_t) (val * (1ULL << 32));
	}

	return ret;
}

static struct drm_colorop_matrix *
drm_colorop_matrix_create(struct drm_device *device,
			  struct weston_color_transform *xform,
			  struct drm_color_ctm_3x4 *matrix)
{
	struct drm_backend *b = device->backend;
	struct drm_colorop_matrix *colorop_mat;
	uint32_t blob_id;
	int ret;

	ret = drmModeCreatePropertyBlob(device->drm.fd, matrix,
					sizeof(*matrix), &blob_id);
	if (ret < 0) {
		drm_debug(b, "[colorop] failed to create blob for matrix\n");
		return NULL;
	}

	colorop_mat = xzalloc(sizeof(*colorop_mat));

	colorop_mat->blob_id = blob_id;
	colorop_mat->device = device;
	colorop_mat->xform = xform;
	wl_list_insert(&device->drm_colorop_matrix_list, &colorop_mat->link);
	colorop_mat->destroy_listener.notify = drm_colorop_matrix_destroy_handler;
	wl_signal_add(&xform->destroy_signal, &colorop_mat->destroy_listener);

	return colorop_mat;
}

static struct drm_colorop_matrix *
drm_colorop_matrix_from_mapping(struct drm_device *device,
				struct weston_color_transform *xform,
				struct weston_color_mapping *mapping)
{
	struct drm_backend *b = device->backend;
	struct drm_colorop_matrix *colorop_mat;
	struct drm_color_ctm_3x4 *mat_3x4;
	unsigned int row, col;
	float val;

	/* No need to create, colorop matrix already exists. */
	colorop_mat = drm_colorop_matrix_search(device, xform);
	if (colorop_mat)
		return colorop_mat;

	mat_3x4 = xzalloc(sizeof(*mat_3x4));

	/**
	 * mapping->u.mat.matrix is in column-major order. We transpose it and
	 * also add a new column with the offset. Also, kernel requires the
	 * values in S31.32 sign-magnitude representation.
	 *
	 * TODO: maybe simplify this with linalg.h somehow?
	 */
	for (row = 0; row < 3; row++) {
		for (col = 0; col < 3; col++) {
			val = mapping->u.mat.matrix.colmaj[col * 3 + row];
			mat_3x4->matrix[row * 4 + col] = float_to_s31_32_sign_magnitude(val);
		}
		val = mapping->u.mat.offset.el[row];
		mat_3x4->matrix[row * 4 + 3] = float_to_s31_32_sign_magnitude(val);
	}

	colorop_mat = drm_colorop_matrix_create(device, xform, mat_3x4);
	free(mat_3x4);
	if (!colorop_mat) {
		drm_debug(b, "[colorop] failed to create colorop matrix from mapping\n");
		return NULL;
	}

	return colorop_mat;
}

/**
 * Given a TF, returns a corresponding enum wdrm_colorop_curve_1d.
 *
 * @param tf_info The transfer function.
 * @param tf_direction Determines if this tries to find a colorop curve type
 * that corresponds to the mathematical forward or the inverse of the tf.
 * @return The corresponding colorop curve type, or WDRM_COLOROP_CURVE_1D__COUNT
 * if there's none.
 */
enum wdrm_colorop_curve_1d
weston_tf_to_colorop_curve(const struct weston_color_tf_info *tf_info,
			   enum weston_tf_direction tf_direction)
{
	enum weston_transfer_function tf = tf_info->tf;

	/* TODO: move this to 'color-properties.c'? */

	switch (tf) {
	case WESTON_TF_GAMMA22:
		return (tf_direction == WESTON_INVERSE_TF) ?
			WDRM_COLOROP_CURVE_1D_GAMMA_22_INV :
			WDRM_COLOROP_CURVE_1D_GAMMA_22;
	case WESTON_TF_SRGB:
		/* sRGB piece-wise is the EOTF, and its inverse is the OETF. */
		return (tf_direction == WESTON_INVERSE_TF) ?
			WDRM_COLOROP_CURVE_1D_SRGB_INV_EOTF :
			WDRM_COLOROP_CURVE_1D_SRGB_EOTF;
	case WESTON_TF_ST2084_PQ:
		/**
		 * The PQ transfer function, scaled by 125.0f, so that 10,000
		 * nits correspond to 125.0f.
		 *
		 * We handle this by adding a multiplier colorop to scale things
		 * up or down, depending if we have the EOTF or its inverse.
		 * See drm_color_pipeline_state_from_xform_steps().
		 */
		return (tf_direction == WESTON_INVERSE_TF) ?
			WDRM_COLOROP_CURVE_1D_PQ_125_INV_EOTF :
			WDRM_COLOROP_CURVE_1D_PQ_125_EOTF;
	default:
		return WDRM_COLOROP_CURVE_1D__COUNT;
	}
}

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

static struct drm_colorop *
drm_colorop_iterate(struct drm_color_pipeline *pipeline, struct drm_colorop *iter)
{
	struct wl_list *list = &pipeline->colorop_list;
	struct wl_list *node;

	if (iter)
		node = iter->link.next;
	else
		node = list->next;

	if (node == list)
		return NULL;

	return container_of(node, struct drm_colorop, link);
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

static bool
is_colorop_compatible_with_curve(struct weston_compositor *compositor,
				 struct drm_colorop *colorop,
				 struct weston_color_curve *curve)
{
	struct weston_color_curve_parametric param;
	struct drm_property_info *prop_info;
	enum wdrm_colorop_curve_1d curve_type;
	bool ret;

	if (colorop->type == WDRM_COLOROP_TYPE_1D_CURVE) {
		if (curve->type != WESTON_COLOR_CURVE_TYPE_ENUM)
			return false;

		curve_type = weston_tf_to_colorop_curve(curve->u.enumerated.tf.info,
							curve->u.enumerated.tf_direction);
		if (curve_type == WDRM_COLOROP_CURVE_1D__COUNT)
			return false;

		prop_info = &colorop->props[WDRM_COLOROP_CURVE_1D];
		if (!prop_info->enum_values[curve_type].valid)
			return false;

		return true;
	} else if (colorop->type == WDRM_COLOROP_TYPE_1D_LUT) {
		switch (curve->type) {
		case WESTON_COLOR_CURVE_TYPE_LUT_3x1D:
			return true;
		case WESTON_COLOR_CURVE_TYPE_PARAMETRIC:
			/* Parametric can be lowered to LUT. */
			return true;
		case WESTON_COLOR_CURVE_TYPE_ENUM:
			switch (curve->u.enumerated.tf.info->tf) {
			case WESTON_TF_ST2084_PQ:
				/* This TF is implemented, so we can lower curve to LUT. */
				return true;
			default:
				/* If we can lower the TF to parametric, we can use it
				 * to create a LUT. */
				ret = weston_color_curve_enum_get_parametric(compositor,
									     &curve->u.enumerated,
									     &param);
				return ret;
			}
		case WESTON_COLOR_CURVE_TYPE_IDENTITY:
			/* Dead code, function never called for IDENTITY. */
			weston_assert_not_reached(compositor,
						  "no need to get colorop for identity curve");
		}

		return false;
	}

	return false;
}

static struct drm_colorop *
search_colorop_compatible_curve(struct drm_color_pipeline *pipeline,
				struct drm_colorop *previous_colorop,
				struct weston_color_curve *curve,
				enum allow_lower_curve_policy policy)
{
	struct drm_backend *b = pipeline->plane->device->backend;
	struct drm_colorop *colorop = previous_colorop;

	/**
	 * Identity curve should not need a colorop, so calling this func for
	 * IDENTITY is not allowed.
	 */
	weston_assert_u32_ne(b->compositor,
			     curve->type, WESTON_COLOR_CURVE_TYPE_IDENTITY);

	while ((colorop = drm_colorop_iterate(pipeline, colorop))) {
		switch (curve->type) {
		case WESTON_COLOR_CURVE_TYPE_ENUM:
			if (colorop->type == WDRM_COLOROP_TYPE_1D_CURVE &&
			    is_colorop_compatible_with_curve(b->compositor, colorop, curve))
				return colorop;
			else if (colorop->type == WDRM_COLOROP_TYPE_1D_LUT &&
				 policy == YES_ALLOW_LOWER_CURVE &&
				 is_colorop_compatible_with_curve(b->compositor, colorop, curve))
				return colorop;
			break;
		case WESTON_COLOR_CURVE_TYPE_PARAMETRIC:
		case WESTON_COLOR_CURVE_TYPE_LUT_3x1D:
			if (colorop->type == WDRM_COLOROP_TYPE_1D_LUT)
				return colorop;
			break;
		case WESTON_COLOR_CURVE_TYPE_IDENTITY:
			/* Dead code. */
			weston_assert_not_reached(b->compositor,
						  "no need to get colorop for identity curve");
		}

		if (!colorop->can_bypass)
			break;
	}

	return NULL;
}

static struct drm_colorop *
search_colorop_type(struct drm_color_pipeline *pipeline,
		    struct drm_colorop *previous_colorop,
		    enum wdrm_colorop_type type)
{
	struct drm_colorop *colorop = previous_colorop;

	while ((colorop = drm_colorop_iterate(pipeline, colorop))) {
		if (colorop->type == type)
			return colorop;

		if (!colorop->can_bypass)
			break;
	}

	return NULL;
}

static struct drm_colorop_state *
drm_colorop_state_create(struct drm_color_pipeline_state *pipeline_state,
			 struct drm_colorop *colorop,
			 struct drm_colorop_state_object object)
{
	struct drm_colorop_state *colorop_state;

	colorop_state = xzalloc(sizeof(*colorop_state));

	wl_list_insert(&pipeline_state->colorop_state_list, &colorop_state->link);

	colorop_state->colorop = colorop;
	colorop_state->object = object;

	return colorop_state;
}

static void
drm_colorop_state_destroy(struct drm_colorop_state *colorop_state)
{
	wl_list_remove(&colorop_state->link);
	free(colorop_state);
}

static struct drm_color_pipeline_state *
drm_color_pipeline_state_create(struct drm_color_pipeline *pipeline,
				struct weston_color_transform *xform)
{
	struct drm_color_pipeline_state *state;

	state = xzalloc(sizeof(*state));

	state->pipeline = pipeline;
	state->xform = xform;

	wl_list_init(&state->colorop_state_list);

	return state;
}

/**
 * Destroys a color pipeline state.
 *
 * @param state The pipeline state to destroy.
 */
void
drm_color_pipeline_state_destroy(struct drm_color_pipeline_state *state)
{
	struct drm_colorop_state *colorop_state, *tmp_colorop_state;

	if (!state)
		return;

	wl_list_for_each_safe(colorop_state, tmp_colorop_state,
			      &state->colorop_state_list, link)
		drm_colorop_state_destroy(colorop_state);

	free(state);
}

static struct drm_colorop_state *
curve_create_colorop_state(struct drm_color_pipeline_state *pipeline_state,
			   struct drm_colorop *previous_colorop,
			   struct weston_color_transform *xform,
			   enum weston_color_curve_step step,
			   enum allow_lower_curve_policy policy)
{
	struct drm_color_pipeline *pipeline = pipeline_state->pipeline;
	struct weston_compositor *compositor = pipeline->plane->base.compositor;
	struct drm_device *device = pipeline->plane->device;
	struct weston_color_curve *curve;
	struct drm_colorop_state_object object;
	struct drm_colorop *colorop;
	uint32_t lut_len;

	curve = (step == WESTON_COLOR_CURVE_STEP_PRE) ? &xform->pre_curve :
							&xform->post_curve;

	if (step == WESTON_COLOR_CURVE_STEP_POST &&
	    curve->type == WESTON_COLOR_CURVE_TYPE_ENUM &&
	    curve->u.enumerated.tf.info->tf == WESTON_TF_ST2084_PQ) {
		/**
		 * enum wdrm_colorop_curve_1d does not have PQ and its inverse,
		 * but PQ and its inverse scaled by 125. This requires us to
		 * include a multiplier colorop in the pipeline, which
		 * complicates things a bit. As post-curves are not common in
		 * input-to-blend color transformations (the kind of xform that
		 * we offload through colorops), we only support offloading PQ
		 * post-curve using 1D LUT.
		 */
		colorop = search_colorop_type(pipeline, previous_colorop,
					      WDRM_COLOROP_TYPE_1D_LUT);
	} else {
		colorop = search_colorop_compatible_curve(pipeline, previous_colorop,
							  curve, policy);
	}

	if (!colorop)
		return NULL;

	switch (colorop->type) {
	case WDRM_COLOROP_TYPE_1D_CURVE:
		object.type = COLOROP_OBJECT_TYPE_CURVE;
		object.curve = curve;
		break;
	case WDRM_COLOROP_TYPE_1D_LUT:
		lut_len = colorop->size;
		object.type = COLOROP_OBJECT_TYPE_3x1D_LUT;
		object.lut_3x1d = drm_colorop_3x1d_lut_from_curve(device, xform,
								  step, lut_len);
		if (!object.lut_3x1d)
			return NULL;
		break;
	default:
		weston_assert_not_reached(compositor,
					  "curve colorop should be 1D curve or 1D LUT");
	}

	return drm_colorop_state_create(pipeline_state, colorop, object);
}

static struct drm_colorop_state *
mapping_create_colorop_state(struct drm_color_pipeline_state *pipeline_state,
			     struct drm_colorop *previous_colorop,
			     struct weston_color_transform *xform,
			     struct weston_color_mapping *mapping)
{
	struct drm_color_pipeline *pipeline = pipeline_state->pipeline;
	struct weston_compositor *compositor = pipeline->plane->base.compositor;
	struct drm_device *device = pipeline->plane->device;
	struct drm_colorop_state_object object;
	struct drm_colorop *colorop;

	/* For now Weston has only matrices color mapping. */
	weston_assert_u32_eq(compositor,
			     mapping->type, WESTON_COLOR_MAPPING_TYPE_MATRIX);

	colorop = search_colorop_type(pipeline, previous_colorop,
				      WDRM_COLOROP_TYPE_CTM_3X4);
	if (!colorop)
		return NULL;

	object.type = COLOROP_OBJECT_TYPE_MATRIX;
	object.mat = drm_colorop_matrix_from_mapping(device, xform,
						     &xform->mapping);
	if (!object.mat)
		return NULL;

	return drm_colorop_state_create(pipeline_state, colorop, object);
}

static struct drm_colorop_state *
multiplier_create_colorop_state(struct drm_color_pipeline_state *pipeline_state,
				struct drm_colorop *first_colorop,
				struct drm_colorop *last_colorop,
				float multiplier)
{
	struct drm_color_pipeline *pipeline = pipeline_state->pipeline;
	struct drm_colorop_state_object object;
	struct drm_colorop *colorop;
	bool found = false;

	/**
	 * The multiplier colorop must be between first_colorop and
	 * last_colorop (excluding both).
	 */
	colorop = first_colorop;
	while ((colorop = drm_colorop_iterate(pipeline, colorop))) {
		if (colorop == last_colorop)
			break;

		if (colorop->type == WDRM_COLOROP_TYPE_MULTIPLIER) {
			found = true;
			break;
		}
	}
	if (!found)
		return NULL;

	object.type = COLOROP_OBJECT_TYPE_MULTIPLIER;
	object.multiplier = multiplier * (1ULL << 32);

	return drm_colorop_state_create(pipeline_state, colorop, object);
}

static struct drm_color_pipeline_state *
drm_color_pipeline_state_from_xform_steps(struct drm_color_pipeline *pipeline,
					  struct weston_color_transform *xform,
					  enum allow_lower_curve_policy policy,
					  const char *indent)
{
	struct drm_backend *b = pipeline->plane->device->backend;
	struct drm_color_pipeline_state *pipeline_state;
	struct drm_colorop_state *colorop_state;
	struct drm_colorop *previous_colorop;
	struct drm_colorop *pre_colorop = NULL;
	struct drm_colorop *post_colorop = NULL;
	uint32_t type;

	pipeline_state = drm_color_pipeline_state_create(pipeline, xform);

	/* First previous_colorop: none. */
	previous_colorop = NULL;

	/* Find colorop for pre-curve. */
	type = xform->pre_curve.type;
	if (type != WESTON_COLOR_CURVE_TYPE_IDENTITY) {
		colorop_state = curve_create_colorop_state(pipeline_state,
							   previous_colorop, xform,
							   WESTON_COLOR_CURVE_STEP_PRE,
							   policy);
		if (!colorop_state)
			goto err;

		pre_colorop = colorop_state->colorop;
		previous_colorop = pre_colorop;
	}

	/* Find colorop for color mapping. */
	type = xform->mapping.type;
	if (type != WESTON_COLOR_MAPPING_TYPE_IDENTITY) {
		colorop_state = mapping_create_colorop_state(pipeline_state,
							     previous_colorop,
							     xform, &xform->mapping);
		if (!colorop_state)
			goto err;

		previous_colorop = colorop_state->colorop;
	}

	/* Find colorop for post-curve. */
	type = xform->post_curve.type;
	if (type != WESTON_COLOR_CURVE_TYPE_IDENTITY) {
		colorop_state = curve_create_colorop_state(pipeline_state,
							   previous_colorop, xform,
							   WESTON_COLOR_CURVE_STEP_POST,
							   policy);
		if (!colorop_state)
			goto err;

		post_colorop = colorop_state->colorop;
	}

	/**
	 * Pre-curve may need a multiplier. We still don't support that for
	 * post-curve, mainly because it's probably useless and complicates
	 * things. See curve_create_colorop_state().
	 */
	if (pre_colorop && pre_colorop->type == WDRM_COLOROP_TYPE_1D_CURVE) {
		struct weston_color_curve *curve = &xform->pre_curve;
		float multiplier;

		assert(curve->type == WESTON_COLOR_CURVE_TYPE_ENUM);
		if (curve->u.enumerated.tf.info->tf == WESTON_TF_ST2084_PQ) {
			/**
			 * If the colorop is 1D CURVE and our curve represents
			 * the PQ EOTF, we need to take into consideration that
			 * enum wdrm_colorop_curve_1d only supports PQ scaled by
			 * 125. So We need a multiplier colorop after the curve
			 * to normalize that to [0, 1]. This multiplier may be
			 * before/after the color mapping, it doesn't matter.
			 * But it needs to be before post-curve (if we have one,
			 * which is unlikely). Something similar happens to its
			 * inverse (PQ EOTF 125 inverse): as it expects values
			 * in the [0, 125] range, we need a multiplier before
			 * the pre-curve to scale up input.
			 */
			if (curve->u.enumerated.tf_direction == WESTON_FORWARD_TF) {
				multiplier = 1.0f / 125.0f;
				colorop_state =
					multiplier_create_colorop_state(pipeline_state,
									pre_colorop,
									post_colorop,
									multiplier);
			} else {
				multiplier = 125.0f;
				colorop_state =
					multiplier_create_colorop_state(pipeline_state,
									NULL, /* first colorop (none) */
									pre_colorop,
									multiplier);
			}

			if (!colorop_state)
				goto err;
		}
	}

	drm_debug(b, "%s[colorop] color pipeline id %u IS compatible with xform t%u;\n" \
		     "%s          policy: %s\n",
		     indent, pipeline->id, xform->id, indent,
		     allow_lower_curve_policy_str(policy));
	return pipeline_state;

err:
	drm_color_pipeline_state_destroy(pipeline_state);
	drm_debug(b, "%s[colorop] color pipeline id %u NOT compatible with xform t%u;\n" \
		     "%s          policy: %s\n",
		     indent, pipeline->id, xform->id, indent,
		     allow_lower_curve_policy_str(policy));
	return NULL;
}

static struct drm_color_pipeline_state *
drm_color_pipeline_state_from_xform_decomposed(struct drm_color_pipeline *pipeline,
					       struct weston_color_transform *xform,
					       const char *indent)
{
	struct drm_device *device = pipeline->plane->device;
	struct drm_backend *b = device->backend;
	struct drm_color_pipeline_state *pipeline_state = NULL;
	struct drm_colorop *colorop_3x1d_lut, *colorop_3d_lut;
	struct drm_colorop_state_object object_3x1d_lut, object_3d_lut;
	struct drm_colorop_3d_lut *lut_3d;
	struct drm_colorop_3x1d_lut *lut_3x1d;

	/* Find colorop for shaper (3x1D LUT). */
	colorop_3x1d_lut = search_colorop_type(pipeline,
					       NULL, /* previous colorop (none) */
					       WDRM_COLOROP_TYPE_1D_LUT);
	if (!colorop_3x1d_lut)
		goto out;

	/* Find colorop for 3D LUT. */
	colorop_3d_lut = search_colorop_type(pipeline,
					     colorop_3x1d_lut, /* previous colorop */
					     WDRM_COLOROP_TYPE_3D_LUT);
	if (!colorop_3d_lut)
		goto out;

	/* Create the 3x1D LUT and 3D LUT objects. */
	if (!drm_colorop_3x1d_lut_and_3d_lut_from_xform(device, xform,
							colorop_3x1d_lut->size,
							colorop_3d_lut->size,
							&lut_3x1d, &lut_3d))
		goto out;

	/* Create pipeline state and fill with the colorops. */
	pipeline_state = drm_color_pipeline_state_create(pipeline, xform);

	object_3x1d_lut.type = COLOROP_OBJECT_TYPE_3x1D_LUT;
	object_3x1d_lut.lut_3x1d = lut_3x1d;
	drm_colorop_state_create(pipeline_state, colorop_3x1d_lut, object_3x1d_lut);

	object_3d_lut.type = COLOROP_OBJECT_TYPE_3D_LUT;
	object_3d_lut.lut_3d = lut_3d;
	drm_colorop_state_create(pipeline_state, colorop_3d_lut, object_3d_lut);

out:
	drm_debug(b, "%s[colorop] color pipeline id %u %s compatible with xform %p;\n" \
		     "%s          xform decomposed into shaper + 3D LUT\n",
		     indent, pipeline->id,
		     pipeline_state ? "IS" : "NOT",
		     xform, indent);
	return pipeline_state;
}

/**
 * Given a color transformation, returns a color pipeline state that can
 * be used to offload such xform to KMS.
 *
 * @param plane The DRM plane that we plan to use to offload the view.
 * @param xform The xform to offload.
 * @param indent To print debug error messages with proper indentation.
 * @return The color pipeline state, or NULL if no color pipelines are
 * compatible with the xform.
 */
struct drm_color_pipeline_state *
drm_color_pipeline_state_from_xform(struct drm_plane *plane,
				    struct weston_color_transform *xform,
				    const char *indent)
{
	struct drm_backend *b = plane->device->backend;
	struct drm_color_pipeline_state *pipeline_state;
	unsigned int i, mode_index;
	enum allow_lower_curve_policy policy;
	enum allow_lower_curve_policy policy_modes[2] = {
		NOT_ALLOW_LOWER_CURVE, YES_ALLOW_LOWER_CURVE
	};

	drm_debug(b, "%s[colorop] searching color pipeline compatible with xform t%u\n",
		     indent, xform->id);

	/**
	 * Try to find a compatible pipeline.
	 *
	 * First, we try to find a compatible pipeline but not allowing Weston
	 * enumerated color curves to be lowered to parametric. If we can't find
	 * something, we start allowing that.
	 */
	if (xform->steps_valid) {
		/* TODO: any better way to loop the enum? */
		for (mode_index = 0; mode_index < ARRAY_LENGTH(policy_modes); mode_index++) {
			policy = policy_modes[mode_index];
			for (i = 0; i < plane->num_color_pipelines; i++) {
				pipeline_state =
					drm_color_pipeline_state_from_xform_steps(&plane->pipelines[i],
										  xform, policy, indent);
				if (pipeline_state)
					return pipeline_state;
			}
		}
	}

	/**
	 * Either the pipelines are not compatible with our xform or we were
	 * unable to optimize the xform to steps. Our last resource would be
	 * crafting a shaper + 3D LUT from the xform. Let's check if any
	 * pipelines would be able to handle that.
	 */
	for (i = 0; i < plane->num_color_pipelines; i++) {
		pipeline_state =
			drm_color_pipeline_state_from_xform_decomposed(&plane->pipelines[i],
								       xform, indent);
		if (pipeline_state)
			return pipeline_state;
	}

	return NULL;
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
