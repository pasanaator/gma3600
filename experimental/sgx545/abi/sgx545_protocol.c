// SPDX-License-Identifier: GPL-2.0-only
#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/string.h>
#else
#include <errno.h>
#include <string.h>
#endif
#include "sgx545_abi.h"
#include "sgx545_render.h"

static int client_request_info(struct sgx545_session *s, const struct sgx545_bridge_ops *ops,
	void *ctx, const struct sgx545_bridge_request *r, __u32 cmd)
{
	struct sgx545_client_info_out client = {0};
	struct sgx545_internal_info_out internal = {0};
	struct sgx545_handle_out reply = {0};
	__u32 in[2];
	int ret;

	if (!ops->client_info)
		return -EOPNOTSUPP;
	if (!s->services || s->services != r->services || !s->device || s->initializer)
		return -ENOENT;
	if (cmd == SGX545_CMD_RELEASE_CLIENT) {
		/* Intel appends a copy of SGX_CLIENT_INFO. Ignore every field. */
		if ((r->in_size != 248 && r->in_size != 8) || (r->out_size != 8 && r->out_size != 4))
			return -EINVAL;
	} else if (r->in_size != 8 ||
		   r->out_size != (cmd == SGX545_CMD_CLIENT_INFO ? sizeof(client) : sizeof(internal))) {
		return -EINVAL;
	}
	ret = ops->copy_in(ctx, in, r->param_in, sizeof(in));
	if (ret)
		return ret;
	if (in[1] != s->device)
		return -ENOENT;
	if (cmd == SGX545_CMD_RELEASE_CLIENT) {
		if (!s->client_refs)
			return -ENOENT;
		s->client_refs--;
		return ops->copy_out(ctx, r->param_out, &reply, r->out_size);
	}
	if (cmd == SGX545_CMD_CLIENT_INFO && s->client_refs == ~0U)
		return -EOVERFLOW;
	ret = ops->client_info(ctx, &client, &internal);
	if (ret < 0)
		return ret;
	if (cmd == SGX545_CMD_INTERNAL_INFO) {
		internal.error = ret;
		return ops->copy_out(ctx, r->param_out, &internal, sizeof(internal));
	}
	client.error = ret;
	ret = ops->copy_out(ctx, r->param_out, &client, sizeof(client));
	if (!ret && !client.error)
		s->client_refs++;
	return ret;
}

static int sgx_misc_request(const struct sgx545_session *s, const struct sgx545_bridge_ops *ops,
	void *ctx, const struct sgx545_bridge_request *r)
{
	struct sgx545_misc32 info = {0};
	struct sgx545_handle_out reply = {0};
	__u32 in[3];
	int ret;

	if (!ops->sgx_misc)
		return -EOPNOTSUPP;
	if (!s->services || s->services != r->services || !s->device || s->initializer)
		return -ENOENT;
	if (r->in_size != sizeof(in) || (r->out_size != 4 && r->out_size != sizeof(reply)))
		return -EINVAL;
	ret = ops->copy_in(ctx, in, r->param_in, sizeof(in));
	if (ret)
		return ret;
	if (in[1] != s->device)
		return -ENOENT;
	if (!in[2] || (__u64)in[2] + sizeof(info) > (1ULL << 32))
		return -EFAULT;
	/* Read only the selector. Never import debug pointers or echo a union
	 * supplied by the caller. The result is a separate, zeroed record. */
	ret = ops->copy_in(ctx, &info.request, in[2], sizeof(info.request));
	if (ret)
		return ret;
	if (info.request > SGX545_MISC_DRIVER)
		return -EOPNOTSUPP;
	ret = ops->sgx_misc(ctx, &info);
	if (ret < 0)
		return ret;
	reply.error = ret;
	if (!ret) {
		ret = ops->copy_out(ctx, in[2], &info, sizeof(info));
		if (ret)
			return ret;
	}
	return ops->copy_out(ctx, r->param_out, &reply, r->out_size);
}

static int submit_request(const struct sgx545_session *s, const struct sgx545_bridge_ops *ops,
	void *ctx, const struct sgx545_bridge_request *r, __u32 cmd)
{
	struct sgx545_submission input = {0};
	struct sgx545_handle_out reply = {0};
	struct sgx545_kick32 *k = &input.kick;
	struct sgx545_transfer32 *t = &input.transfer;
	__u32 length = cmd == SGX545_CMD_KICK ? sizeof(*k) : sizeof(*t);
	int ret;

	if (!ops->submit)
		return -EOPNOTSUPP;
	if (r->in_size != length || (r->out_size != 4 && r->out_size != 8))
		return -EINVAL;
	if (!s->services || s->services != r->services || !s->device || !s->context)
		return -ENOENT;
	ret = ops->copy_in(ctx, &input, r->param_in, length);
	if (ret)
		return ret;
	/* Intel only consumes the optional job context for FIX_HW_BRN_31620,
	 * absent on SGX545 profile 10131. Bind an omitted word to the file's
	 * sole active context. Registration still requires the exact token. */
	if (cmd == SGX545_CMD_KICK) {
		if (k->device != s->device || (k->context && k->context != s->context))
			return -ENOENT;
		k->context = s->context;
		if (k->first > 1 || k->last > 1 || k->dependency > 1 ||
		    (k->dependency && !k->ta3d_sync) || k->src_count > 8 ||
		    k->dst_count > SGX545_MAX_DESTINATIONS || k->ta_count > 32 || k->d3_count > 4)
			return -EINVAL;
		if (k->dst_count) {
			length = k->dst_count * sizeof(input.dst[0]);
			if (!k->dst_pointer || (__u64)k->dst_pointer + length > (1ULL << 32))
				return -EFAULT;
			ret = ops->copy_in(ctx, input.dst, k->dst_pointer, length);
			if (ret)
				return ret;
		}
		/* No user address or user-selected firmware entry reaches the backend. */
		k->dst_pointer = k->service = k->cache = 0;
	} else {
		if (t->device != s->device || (t->context && t->context != s->context))
			return -ENOENT;
		t->context = s->context;
		if (t->src_count > 5 || t->dst_count > 5)
			return -EINVAL;
		/* Multipass transfers retaining earlier counters need separate tracking. */
		if (t->tq_flags & ~0x0cU)
			return -EOPNOTSUPP;
	}
	ret = ops->submit(ctx, cmd, &input);
	if (ret < 0)
		return ret;
	reply.error = ret;
	return ops->copy_out(ctx, r->param_out, &reply, r->out_size);
}

int sgx545_session_close(struct sgx545_session *s,
	const struct sgx545_bridge_ops *ops, void *ctx)
{
	int ret;

	if (!s->services)
		return 0;
	ret = ops->disconnect(ctx);
	if (!ret)
		memset(s, 0, sizeof(*s));
	return ret;
}

int sgx545_bridge_execute(struct sgx545_session *s,
	const struct sgx545_bridge_ops *ops, void *ctx,
	const struct sgx545_bridge_request *r)
{
	union {
		struct sgx545_connect_out connect;
		struct sgx545_enumerate_out enumerate;
		struct sgx545_intel_enumerate_out32 intel_enumerate;
		struct sgx545_handle_out handle;
		struct sgx545_init_info_out init_info;
		struct sgx545_alloc_shared_out allocated;
		struct sgx545_map_info_out mapped;
		struct sgx545_release_map_out released;
		struct sgx545_alloc_device_out device;
		struct sgx545_context_out context;
		struct sgx545_heap_info_out heaps;
		struct sgx545_hw_context_out hw;
	} out = {0};
	__u32 in[15] = {0}, cmd, token = 0, out_size, i;
	int ret, copied, rollback = 0, created = 0;

	if ((r->bridge_id & ~0xffU) != SGX545_COMMAND_BASE)
		return -EINVAL;
	cmd = r->bridge_id & 0xffU;
	switch (cmd) {
	case SGX545_CMD_SGX_MISC:
		return sgx_misc_request(s, ops, ctx, r);
	case SGX545_CMD_CLIENT_INFO:
	case SGX545_CMD_RELEASE_CLIENT:
	case SGX545_CMD_INTERNAL_INFO:
		return client_request_info(s, ops, ctx, r, cmd);
	case SGX545_CMD_KICK:
	case SGX545_CMD_TRANSFER:
		return submit_request(s, ops, ctx, r, cmd);
	case SGX545_CMD_CONNECT:
		out_size = r->out_size;
		if ((out_size != 8 && out_size != sizeof(out.connect)) || r->in_size != 8 || r->services)
			return -EINVAL;
		break;
	case SGX545_CMD_ACQUIRE:
		out_size = sizeof(out.handle);
		if (r->in_size != 12)
			return -EINVAL;
		break;
	case SGX545_CMD_CREATE_CONTEXT:
		out_size = sizeof(out.context);
		if (r->in_size != 8)
			return -EINVAL;
		break;
	case SGX545_CMD_REGISTER_RENDER:
	case SGX545_CMD_REGISTER_TRANSFER:
		out_size = sizeof(out.hw);
		if (r->in_size != 24)
			return -EINVAL;
		break;
	case SGX545_CMD_UNREGISTER_RENDER:
	case SGX545_CMD_UNREGISTER_TRANSFER:
		out_size = r->out_size;
		if (r->in_size != 16 || (out_size != 4 && out_size != 8))
			return -EINVAL;
		break;
	case SGX545_CMD_DESTROY_CONTEXT:
		out_size = r->out_size;
		if (r->in_size != 12 || (out_size != 4 && out_size != 8))
			return -EINVAL;
		break;
	case SGX545_CMD_HEAP_INFO:
		out_size = sizeof(out.heaps);
		if (r->in_size != 12)
			return -EINVAL;
		break;
	case SGX545_CMD_ALLOC_DEVICE:
		out_size = sizeof(out.device);
		if (r->in_size != 24)
			return -EINVAL;
		break;
	case SGX545_CMD_FREE_DEVICE:
		out_size = r->out_size;
		if (out_size != 4 && out_size != 8)
			return -EINVAL;
		/* Intel 20120717 appends an untrusted 48-byte client record. */
		if (r->in_size != 12 && r->in_size != 12 + sizeof(struct sgx545_client_mem32))
			return -EINVAL;
		break;
	case SGX545_CMD_ALLOC_SHARED:
		out_size = sizeof(out.allocated);
		if (r->in_size != 12)
			return -EINVAL;
		break;
	case SGX545_CMD_FREE_SHARED:
		out_size = sizeof(__u32);
		if (r->in_size != 8 + sizeof(struct sgx545_client_mem32))
			return -EINVAL;
		break;
	case SGX545_CMD_MAP_INFO:
		out_size = sizeof(out.mapped);
		if (r->in_size != 8)
			return -EINVAL;
		break;
	case SGX545_CMD_RELEASE_MAP:
		out_size = sizeof(out.released);
		if (r->in_size != 8) return -EINVAL;
		break;
	case SGX545_CMD_INIT_INFO:
		out_size = sizeof(out.init_info);
		if (r->in_size != 8)
			return -EINVAL;
		break;
	case SGX545_CMD_INIT_DISCONNECT:
		out_size = sizeof(out.handle);
		if (r->in_size != 8)
			return -EINVAL;
		break;
	case SGX545_CMD_ENUMERATE:
		out_size = r->out_size;
		if ((out_size != sizeof(out.enumerate) && out_size != sizeof(out.intel_enumerate)) ||
		    (r->in_size != 0 && r->in_size != 4))
			return -EINVAL;
		break;
	case SGX545_CMD_DISCONNECT:
	case SGX545_CMD_INIT_CONNECT:
		out_size = sizeof(out.handle);
		if (r->in_size != 0 && r->in_size != 4)
			return -EINVAL;
		break;
	default:
		return -EOPNOTSUPP;
	}
	if (r->out_size != out_size)
		return -EINVAL;
	if (cmd != SGX545_CMD_CONNECT && (!s->services || r->services != s->services))
		return -ENOENT;
	if (r->in_size) {
		ret = ops->copy_in(ctx, in, r->param_in, r->in_size);
		if (ret)
			return ret;
	}
	/* Intel's ui32BridgeFlags word is reserved and ignored by its handlers.
	 * CONNECT's documented service flags affect only PDump, which is absent
	 * from this port. Keep rejecting unknown service bits rather than inventing
	 * their semantics. Neither field selects commands or grants privileges. */
	if (cmd == SGX545_CMD_CONNECT && (in[1] & ~SGX545_CONNECT_PDUMP_FLAGS))
		return -EOPNOTSUPP;

	switch (cmd) {
	case SGX545_CMD_CONNECT:
		if (s->services) {
			out.connect.services_lo = s->services;
			ret = 0;
		} else {
			ret = ops->connect(ctx, &token);
			if (!ret && !token) {
				ops->disconnect(ctx);
				return -EIO;
			}
			if (!ret) {
				created = 1;
				out.connect.services_lo = token;
			}
		}
		if (ret < 0)
			return ret;
		out.connect.error = ret;
		break;
	case SGX545_CMD_ENUMERATE: {
		struct sgx545_enumerate_out devices = {0};
		ret = ops->enumerate(ctx, &devices);
		if (ret < 0)
			return ret;
		if (devices.count > SGX545_MAX_DEVICES)
			return -EOVERFLOW;
		if (out_size == sizeof(out.intel_enumerate)) {
			out.intel_enumerate.error = ret;
			out.intel_enumerate.count = devices.count;
			for (i = 0; i < devices.count; i++) {
				out.intel_enumerate.devices[i].type = devices.devices[i].type;
				out.intel_enumerate.devices[i].device_class = devices.devices[i].device_class;
				out.intel_enumerate.devices[i].index = devices.devices[i].index;
			}
		} else {
			out.enumerate = devices;
			out.enumerate.error = ret;
		}
		break;
	}
	case SGX545_CMD_ACQUIRE:
		/* Intel uses UNKNOWN to select an enumerated device by index. The
		 * restricted backend still resolves only our SGX device by that index;
		 * normalize the selector so repeat queries can use either form. */
		if (in[2] != SGX545_DEVICE_TYPE_UNKNOWN && in[2] != SGX545_DEVICE_TYPE)
			return -EOPNOTSUPP;
		if (s->device) {
			if (in[1] != s->device_index || s->device_type != SGX545_DEVICE_TYPE)
				return -EOPNOTSUPP;
			out.handle.handle = s->device;
			ret = 0;
		} else {
			ret = ops->acquire(ctx, in[1], SGX545_DEVICE_TYPE, &token);
			if (!ret && !token) {
				ops->release_device(ctx);
				return -EIO;
			}
			if (!ret) {
				created = 1;
				out.handle.handle = token;
			}
		}
		if (ret < 0)
			return ret;
		out.handle.error = ret;
		break;
	case SGX545_CMD_DISCONNECT:
		ret = sgx545_session_close(s, ops, ctx);
		if (ret < 0)
			return ret;
		out.handle.error = ret;
		break;
	case SGX545_CMD_INIT_CONNECT:
		if (s->context)
			return -EBUSY;
		ret = ops->init_connect(ctx);
		if (ret < 0)
			return ret;
		created = !ret;
		out.handle.error = ret;
		break;
	case SGX545_CMD_INIT_DISCONNECT:
		/* Successful finalization would enable hardware. Abort is the only path. */
		if (in[1])
			return -EOPNOTSUPP;
		if (!s->initializer)
			return -EACCES;
		ret = ops->init_abort(ctx, 0);
		if (ret < 0)
			return ret;
		if (!ret)
			s->initializer = 0;
		out.handle.error = ret;
		break;
	case SGX545_CMD_INIT_INFO:
		if (!s->initializer)
			return -EACCES;
		if (!s->device || in[1] != s->device)
			return -ENOENT;
		ret = ops->init_info(ctx, &out.init_info);
		if (ret < 0)
			return ret;
		created = !ret && !s->init_info;
		out.init_info.error = ret;
		break;
	case SGX545_CMD_ALLOC_SHARED:
		if (!s->initializer)
			return -EACCES;
		if (in[1] != SGX545_BUFFER_WC)
			return -EOPNOTSUPP;
		if (!in[2] || in[2] > SGX545_BUFFER_MAX_BYTES)
			return -EINVAL;
		ret = ops->alloc_shared(ctx, in[1], in[2], &out.allocated);
		if (ret < 0)
			return ret;
		out.allocated.error = ret;
		created = !ret;
		break;
	case SGX545_CMD_FREE_SHARED:
		/* The legacy trailing client record contains no trusted pointers. */
		ret = ops->free_shared(ctx, in[1]);
		if (ret < 0)
			return ret;
		out.handle.error = ret;
		break;
	case SGX545_CMD_MAP_INFO:
		ret = ops->map_info(ctx, in[1], &out.mapped);
		if (ret < 0)
			return ret;
		out.mapped.error = ret;
		break;
	case SGX545_CMD_RELEASE_MAP:
		ret = ops->release_map(ctx, in[1], &out.released);
		if (ret < 0) return ret;
		out.released.error = ret;
		break;
	case SGX545_CMD_REGISTER_RENDER:
	case SGX545_CMD_REGISTER_TRANSFER: {
		unsigned char image[SGX545_TRANSFER_CONTEXT_BYTES];
		__u32 bytes = cmd == SGX545_CMD_REGISTER_RENDER ?
			SGX545_RENDER_CONTEXT_BYTES : SGX545_TRANSFER_CONTEXT_BYTES;

		if (!s->context || in[5] != s->context || !s->device || in[1] != s->device)
			return -ENOENT;
		if (in[3] != bytes || in[4] > bytes - sizeof(__u32))
			return -EINVAL;
		if (!in[2] || (__u64)in[2] + bytes > (1ULL << 32))
			return -EFAULT;
		ret = ops->copy_in(ctx, image, in[2], bytes);
		if (ret)
			return ret;
		ret = ops->register_hw(ctx, cmd, image, bytes, in[4], &out.hw);
		if (ret < 0)
			return ret;
		out.hw.error = ret;
		created = !ret;
		break;
	}
	case SGX545_CMD_UNREGISTER_RENDER:
	case SGX545_CMD_UNREGISTER_TRANSFER:
		if (!s->context || !s->device || in[2] != s->device)
			return -ENOENT;
		if (in[1] > 1)
			return -EINVAL;
		/* Even a forced cleanup must respect object type and ownership. */
		ret = ops->unregister_hw(ctx, cmd == SGX545_CMD_UNREGISTER_RENDER ?
			SGX545_CMD_REGISTER_RENDER : SGX545_CMD_REGISTER_TRANSFER, in[3]);
		if (ret < 0)
			return ret;
		out.handle.error = ret;
		break;
	case SGX545_CMD_CREATE_CONTEXT:
		if (s->initializer || s->init_info)
			return -EBUSY;
		if (!s->device || in[1] != s->device)
			return -ENOENT;
		if (s->context_refs == ~0U)
			return -EOVERFLOW;
		ret = ops->create_context(ctx, &out.context);
		if (ret < 0)
			return ret;
		out.context.error = ret;
		created = !ret && !s->context;
		break;
	case SGX545_CMD_HEAP_INFO:
	case SGX545_CMD_DESTROY_CONTEXT:
		if (!s->device || in[1] != s->device || !s->context || in[2] != s->context)
			return -ENOENT;
		if (cmd == SGX545_CMD_HEAP_INFO) {
			ret = ops->heap_info(ctx, &out.heaps);
		} else {
			/* Multiple opens of this file's context share a single native
			 * reference. Commit destruction before the user copy, like FREE. */
			ret = s->context_refs == 1 ? ops->destroy_context(ctx) : 0;
			if (!ret) {
				s->context_refs--;
				if (!s->context_refs)
					s->context = 0;
			}
		}
		if (ret < 0)
			return ret;
		out.handle.error = ret;
		break;
	case SGX545_CMD_ALLOC_DEVICE:
		if (!s->context && (!s->initializer || !s->init_info))
			return -EACCES;
		if (!s->device || in[1] != s->device)
			return -ENOENT;
		if (!sgx545_device_flags_valid(s->context ?
		    (in[3] & ~SGX545_BUFFER_SINGLE) | SGX545_DEVICE_NO_SYNC : in[3]))
			return -EOPNOTSUPP;
		if (!(in[3] & SGX545_DEVICE_NO_SYNC) &&
		    (!r->param_out || r->param_out > (1ULL << 32) - sizeof(out.device)))
			return -EFAULT;
		if (!in[4] || in[4] > SGX545_BUFFER_MAX_BYTES ||
		    (in[5] && (in[5] > SGX545_BUFFER_MAX_BYTES || (in[5] & (in[5] - 1)))))
			return -EINVAL;
		/* Whole-page backing satisfies every smaller power-of-two alignment.
		 * Preserve the requested byte count; only the internal VA alignment
		 * is strengthened before it reaches the native MMU allocator. */
		ret = ops->alloc_device(ctx, in[2], in[3], in[4], in[5] > 4096 ? in[5] : 4096, &out.device);
		if (ret < 0)
			return ret;
		out.device.error = ret;
		/* Point into the caller's own i386 reply. The client maps the
		 * counter page separately using sync.mapping. */
		if (!ret && out.device.sync.handle)
			out.device.mem.sync_info = (__u32)r->param_out +
				__builtin_offsetof(struct sgx545_alloc_device_out, sync);
		created = !ret;
		break;
	case SGX545_CMD_FREE_DEVICE:
		if (!s->device || in[1] != s->device)
			return -ENOENT;
		ret = ops->free_device(ctx, in[2]);
		if (ret < 0)
			return ret;
		out.handle.error = ret;
		break;
	}
	copied = ops->copy_out(ctx, r->param_out, &out, out_size);
	if (cmd == SGX545_CMD_CREATE_CONTEXT && !ret && !copied) {
		s->context = out.context.context;
		s->context_refs++;
	}
	if (copied && !ret && (cmd == SGX545_CMD_MAP_INFO || cmd == SGX545_CMD_RELEASE_MAP)) {
		rollback = ops->undo_map(ctx, in[1], cmd == SGX545_CMD_RELEASE_MAP);
		if (rollback) return -EIO;
	}
	if (copied && created) {
		if (cmd == SGX545_CMD_CONNECT)
			rollback = ops->disconnect(ctx);
		else if (cmd == SGX545_CMD_ACQUIRE)
			rollback = ops->release_device(ctx);
		else if (cmd == SGX545_CMD_INIT_CONNECT)
			rollback = ops->init_abort(ctx, 1);
		else if (cmd == SGX545_CMD_ALLOC_SHARED)
			rollback = ops->free_shared(ctx, out.allocated.kernel_mem);
		else if (cmd == SGX545_CMD_ALLOC_DEVICE)
			rollback = ops->free_device(ctx, out.device.kernel_mem);
		else if (cmd == SGX545_CMD_CREATE_CONTEXT)
			rollback = ops->destroy_context(ctx);
		else if (cmd == SGX545_CMD_REGISTER_RENDER || cmd == SGX545_CMD_REGISTER_TRANSFER)
			rollback = ops->unregister_hw(ctx, cmd, out.hw.handle);
		else
			rollback = ops->release_init_info(ctx);
	}
	/* Preserve ownership if rollback failed, so close can retry cleanup. */
	if (created && (!copied || rollback)) {
		if (cmd == SGX545_CMD_CONNECT)
			s->services = token;
		else if (cmd == SGX545_CMD_ACQUIRE) {
			s->device = token;
			s->device_index = in[1];
			s->device_type = SGX545_DEVICE_TYPE;
		} else if (cmd == SGX545_CMD_INIT_CONNECT)
			s->initializer = 1;
		else if (cmd == SGX545_CMD_INIT_INFO)
			s->init_info = 1;
	}
	return copied;
}
