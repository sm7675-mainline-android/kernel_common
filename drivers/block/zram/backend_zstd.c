// SPDX-License-Identifier: GPL-2.0-or-later

#define pr_fmt(fmt) "zstd: " fmt

#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>

#define ZSTD_STATIC_LINKING_ONLY
#include <linux/zstd_lib.h>

#include "backend_zstd.h"

struct zstd_ctx {
	ZSTD_CCtx *cctx;
	ZSTD_DCtx *dctx;
	void *cctx_mem;
	void *dctx_mem;
};

struct zstd_params {
	ZSTD_customMem custom_mem;
	ZSTD_CDict *cdict;
	ZSTD_DDict *ddict;
	ZSTD_parameters cprm;
};

static ZSTD_parameters zram_zstd_get_params(int level, size_t src_size)
{
	return ZSTD_getParams(level, src_size, 0);
}

static size_t zram_zstd_compress_cctx(ZSTD_CCtx *cctx, void *dst,
				      size_t dst_capacity, const void *src,
				      size_t src_size,
				      const ZSTD_parameters *parameters)
{
	size_t ret;

	ret = ZSTD_CCtx_reset(cctx, ZSTD_reset_session_and_parameters);
	if (ZSTD_isError(ret))
		return ret;
	ret = ZSTD_CCtx_setPledgedSrcSize(cctx, src_size);
	if (ZSTD_isError(ret))
		return ret;
	ret = ZSTD_CCtx_setParameter(cctx, ZSTD_c_windowLog,
				     parameters->cParams.windowLog);
	if (ZSTD_isError(ret))
		return ret;
	ret = ZSTD_CCtx_setParameter(cctx, ZSTD_c_hashLog,
				     parameters->cParams.hashLog);
	if (ZSTD_isError(ret))
		return ret;
	ret = ZSTD_CCtx_setParameter(cctx, ZSTD_c_chainLog,
				     parameters->cParams.chainLog);
	if (ZSTD_isError(ret))
		return ret;
	ret = ZSTD_CCtx_setParameter(cctx, ZSTD_c_searchLog,
				     parameters->cParams.searchLog);
	if (ZSTD_isError(ret))
		return ret;
	ret = ZSTD_CCtx_setParameter(cctx, ZSTD_c_minMatch,
				     parameters->cParams.minMatch);
	if (ZSTD_isError(ret))
		return ret;
	ret = ZSTD_CCtx_setParameter(cctx, ZSTD_c_targetLength,
				     parameters->cParams.targetLength);
	if (ZSTD_isError(ret))
		return ret;
	ret = ZSTD_CCtx_setParameter(cctx, ZSTD_c_strategy,
				     parameters->cParams.strategy);
	if (ZSTD_isError(ret))
		return ret;
	ret = ZSTD_CCtx_setParameter(cctx, ZSTD_c_contentSizeFlag,
				     parameters->fParams.contentSizeFlag);
	if (ZSTD_isError(ret))
		return ret;
	ret = ZSTD_CCtx_setParameter(cctx, ZSTD_c_checksumFlag,
				     parameters->fParams.checksumFlag);
	if (ZSTD_isError(ret))
		return ret;
	ret = ZSTD_CCtx_setParameter(cctx, ZSTD_c_dictIDFlag,
				     !parameters->fParams.noDictIDFlag);
	if (ZSTD_isError(ret))
		return ret;

	return ZSTD_compress2(cctx, dst, dst_capacity, src, src_size);
}

/*
 * For C/D dictionaries we need to provide zstd with zstd_custom_mem,
 * which zstd uses internally to allocate/free memory when needed.
 */
static void *zstd_custom_alloc(void *opaque, size_t size)
{
	return kvzalloc(size, GFP_NOIO | __GFP_NOWARN);
}

static void zstd_custom_free(void *opaque, void *address)
{
	kvfree(address);
}

static void zstd_release_params(struct zcomp_params *params)
{
	struct zstd_params *zp = params->drv_data;

	params->drv_data = NULL;
	if (!zp)
		return;

	ZSTD_freeCDict(zp->cdict);
	ZSTD_freeDDict(zp->ddict);
	kfree(zp);
}

static int zstd_setup_params(struct zcomp_params *params)
{
	ZSTD_compressionParameters prm;
	struct zstd_params *zp;

	zp = kzalloc_obj(*zp);
	if (!zp)
		return -ENOMEM;

	params->drv_data = zp;
	if (params->level == ZCOMP_PARAM_NOT_SET) {
		params->level = ZSTD_defaultCLevel();
	} else if (params->level < ZSTD_minCLevel() ||
		   params->level > ZSTD_maxCLevel()) {
		pr_err("invalid compression level %d\n", params->level);
		goto error;
	}

	zp->cprm = zram_zstd_get_params(params->level, PAGE_SIZE);

	zp->custom_mem.customAlloc = zstd_custom_alloc;
	zp->custom_mem.customFree = zstd_custom_free;

	prm = ZSTD_getCParams(params->level, PAGE_SIZE, params->dict_sz);

	zp->cdict = ZSTD_createCDict_advanced(params->dict, params->dict_sz,
						      ZSTD_dlm_byRef, ZSTD_dct_auto,
						      prm, zp->custom_mem);
	if (!zp->cdict)
		goto error;

	zp->ddict = ZSTD_createDDict_advanced(params->dict, params->dict_sz,
						      ZSTD_dlm_byRef, ZSTD_dct_auto,
						      zp->custom_mem);
	if (!zp->ddict)
		goto error;

	return 0;

error:
	return -EINVAL;
}

static void zstd_destroy(struct zcomp_ctx *ctx)
{
	struct zstd_ctx *zctx = ctx->context;

	if (!zctx)
		return;

	/*
	 * If ->cctx_mem and ->dctx_mem were allocated then we didn't use
	 * C/D dictionary and ->cctx / ->dctx were "embedded" into these
	 * buffers.
	 *
	 * If otherwise then we need to explicitly release ->cctx / ->dctx.
	 */
	if (zctx->cctx_mem)
		vfree(zctx->cctx_mem);
	else
		ZSTD_freeCCtx(zctx->cctx);

	if (zctx->dctx_mem)
		vfree(zctx->dctx_mem);
	else
		ZSTD_freeDCtx(zctx->dctx);

	kfree(zctx);
}

static int zstd_create(struct zcomp_params *params, struct zcomp_ctx *ctx)
{
	struct zstd_ctx *zctx;
	ZSTD_parameters prm;
	size_t sz;

	zctx = kzalloc_obj(*zctx);
	if (!zctx)
		return -ENOMEM;

	ctx->context = zctx;
	if (params->dict_sz == 0) {
		prm = zram_zstd_get_params(params->level, PAGE_SIZE);
		sz = ZSTD_estimateCCtxSize_usingCParams(prm.cParams);
		zctx->cctx_mem = vzalloc(sz);
		if (!zctx->cctx_mem)
			goto error;

		zctx->cctx = ZSTD_initStaticCCtx(zctx->cctx_mem, sz);
		if (!zctx->cctx)
			goto error;

		sz = ZSTD_estimateDCtxSize();
		zctx->dctx_mem = vzalloc(sz);
		if (!zctx->dctx_mem)
			goto error;

		zctx->dctx = ZSTD_initStaticDCtx(zctx->dctx_mem, sz);
		if (!zctx->dctx)
			goto error;
	} else {
		struct zstd_params *zp = params->drv_data;

		zctx->cctx = ZSTD_createCCtx_advanced(zp->custom_mem);
		if (!zctx->cctx)
			goto error;

		zctx->dctx = ZSTD_createDCtx_advanced(zp->custom_mem);
		if (!zctx->dctx)
			goto error;
	}

	return 0;

error:
	zstd_destroy(ctx);
	return -EINVAL;
}

static int zstd_compress(struct zcomp_params *params, struct zcomp_ctx *ctx,
			 struct zcomp_req *req)
{
	struct zstd_params *zp = params->drv_data;
	struct zstd_ctx *zctx = ctx->context;
	size_t ret;

	if (params->dict_sz == 0)
		ret = zram_zstd_compress_cctx(zctx->cctx, req->dst,
					      req->dst_len, req->src,
					      req->src_len, &zp->cprm);
	else
		ret = ZSTD_compress_usingCDict(zctx->cctx, req->dst,
						req->dst_len, req->src,
						req->src_len, zp->cdict);
	if (ZSTD_isError(ret))
		return -EINVAL;
	req->dst_len = ret;
	return 0;
}

static int zstd_decompress(struct zcomp_params *params, struct zcomp_ctx *ctx,
			   struct zcomp_req *req)
{
	struct zstd_params *zp = params->drv_data;
	struct zstd_ctx *zctx = ctx->context;
	size_t ret;

	if (params->dict_sz == 0)
		ret = ZSTD_decompressDCtx(zctx->dctx, req->dst, req->dst_len,
					   req->src, req->src_len);
	else
		ret = ZSTD_decompress_usingDDict(zctx->dctx, req->dst,
						 req->dst_len, req->src,
						 req->src_len, zp->ddict);
	if (ZSTD_isError(ret))
		return -EINVAL;
	return 0;
}

const struct zcomp_ops backend_zstd = {
	.compress	= zstd_compress,
	.decompress	= zstd_decompress,
	.create_ctx	= zstd_create,
	.destroy_ctx	= zstd_destroy,
	.setup_params	= zstd_setup_params,
	.release_params	= zstd_release_params,
	.name		= "zstd",
};
