// SPDX-License-Identifier: MIT
/* Xorg's AIGLX opens <DRM display driver>_dri.so and asks for its matching
 * extension entry point. The upstream Mesa 26.2.5 DRIL target exposes the
 * same extension list for every KMS-only display, but has no gma3600 name.
 * Forward to the packaged Cedarview entry. GBM and kmsro still select and
 * probe the actual GPU. This library supplies no rendering functions. */
struct __DRIextensionRec;
extern const struct __DRIextensionRec **__driDriverGetExtensions_gma500(void);

const struct __DRIextensionRec **__driDriverGetExtensions_gma3600(void)
{
	return __driDriverGetExtensions_gma500();
}
