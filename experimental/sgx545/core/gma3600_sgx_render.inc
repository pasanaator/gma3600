/* SPDX-License-Identifier: GPL-2.0-only */
/* Included by the bridge under the file and DDK locks. Prepare everything
 * in private memory. A failure must never advance a mapped pending counter
 * or expose a partially populated command to firmware. */
struct gma_sgx_pending {
	u32 token, address;
	struct sgx545_sync_data32 *mapped;
	u32 read_before, write_before, read_after, write_after;
};

struct gma_sgx_render_plan {
	void *shared, *list;
	struct gma_sgx_device_allocation *hw;
	union {
		struct sgx545_ta_shared ta;
		struct sgx545_transfer_shared transfer;
	};
	struct sgx545_dst_list destinations;
	u32 data[6], count;
	/* One for each queue, one dependency, eight sources and sixteen targets. */
	struct gma_sgx_pending pending[3 + 8 + SGX545_MAX_DESTINATIONS];
};

static int render_memory(struct gma_sgx_file *f, u32 token, u32 offset, u32 length, void **out)
{
	struct gma_sgx_device_allocation *a = *device_slot(f, token);
	void *linear;
	u32 bytes;
	int ret;

	if (!a || !a->bm || !a->binding.live || !(a->flags & SGX545_DEVICE_READ))
		return -ENOENT;
	ret = gma_sgx_buffer_describe(f->bridge->buffers, f, token, &linear, &bytes);
	if (ret)
		return ret;
	if (!linear || (offset & 3) || offset > bytes || length > bytes - offset)
		return -EINVAL;
	*out = (unsigned char *)linear + offset;
	return 0;
}

/* Validate a whole status word against requested bytes, excluding page
 * padding. Transfer status records have a VA but no memory handle. */
static int render_status(struct gma_sgx_file *f, u32 token, u32 address)
{
	struct gma_sgx_device_allocation *a;
	u32 bytes;
	void *linear;

	if (!address || (address & 3))
		return -EINVAL;
	for (a = f->device_allocations; a; a = a->next) {
		if ((token && a->token != token) || !(a->flags & SGX545_DEVICE_WRITE) ||
		    !a->bm || !a->binding.live || address < a->binding.address)
			continue;
		if (gma_sgx_buffer_describe(f->bridge->buffers, f, a->token, &linear, &bytes))
			return -EIO;
		if (bytes >= 4 && address - a->binding.address <= bytes - 4)
			return 0;
	}
	return -ENOENT;
}

static int render_lookup_sync(struct gma_sgx_file *f, u32 token,
			      struct sgx545_sync_data32 **mapped, u32 *address)
{
	struct gma_sgx_device_allocation *a;
	void *linear;
	u32 bytes;
	int ret;

	for (a = f->device_allocations; a; a = a->next)
		if (a->sync && a->sync->token == token)
			break;
	if (!a || !a->sync->bm || !a->sync->binding.live)
		return -ENOENT;
	ret = gma_sgx_buffer_describe(f->bridge->buffers, f, token, &linear, &bytes);
	if (ret)
		return ret;
	if (!linear || bytes != sizeof(struct sgx545_sync_data32))
		return -EIO;
	*mapped = linear;
	if (address)
		*address = a->sync->binding.address;
	return 0;
}

/* Signed modular distance handles the transition from UINT_MAX to zero.
 * A single serialized engine cannot have 2^31 operations in flight. */
static bool sync_reached(u32 complete, u32 pending)
{
	return complete - pending < 0x80000000U;
}

/* Called with only the bridge lock. Snapshot the targets once, then look up
 * the buffer again after every sleep. Free, disconnect and detach may have
 * run in the meantime. Client counters never authorize kernel retirement. */
static int bridge_query_blits(struct gma_sgx_file *f, const struct sgx545_bridge_request *r,
			      const struct sgx545_bridge_ops *ops)
{
	struct gma_sgx_bridge *b = f->bridge;
	struct sgx545_sync_data32 *sync;
	u32 in[4], out[2] = {0}, reads = 0, writes = 0;
	u64 started;
	bool first = true;
	int ret;

	if (r->in_size != sizeof(in) || (r->out_size != 4 && r->out_size != sizeof(out)))
		return -EINVAL;
	ret = ops->copy_in(f, in, r->param_in, sizeof(in));
	if (ret)
		return ret;
	if (in[3] > 1)
		return -EINVAL;
	started = ktime_get_ns();
	for (;;) {
		if (!b->online || !f->live_client || !render_available(f))
			return -EACCES;
		if (!r->services || r->services != f->session.services ||
		    !in[1] || in[1] != f->session.device || !f->session.context)
			return -ENOENT;
		ret = render_lookup_sync(f, in[2], &sync, NULL);
		if (ret)
			return ret;
		if (first) {
			reads = READ_ONCE(sync->read_pending);
			writes = READ_ONCE(sync->write_pending);
			first = false;
		}
		if (sync_reached(READ_ONCE(sync->read_complete), reads) &&
		    sync_reached(READ_ONCE(sync->write_complete), writes)) {
			dma_rmb();
			break;
		}
		if (!in[3]) {
			out[0] = SGX545_CMD_NOT_PROCESSED;
			break;
		}
		if (ktime_get_ns() - started >= 500000000ULL) {
			out[0] = SGX545_EVENT_TIMEOUT;
			break;
		}
		mutex_unlock(&b->lock);
		ret = msleep_interruptible(1);
		mutex_lock(&b->lock);
		if (ret)
			return -EINTR;
	}
	return ops->copy_out(f, r->param_out, out, r->out_size);
}

static int render_pending(struct gma_sgx_file *f, struct gma_sgx_render_plan *plan,
			  u32 token, struct gma_sgx_pending **result)
{
	struct gma_sgx_pending *p;
	struct sgx545_sync_data32 *mapped;
	u32 address, i;
	int ret;

	for (i = 0; i < plan->count; i++)
		if (plan->pending[i].token == token) {
			*result = &plan->pending[i];
			return 0;
		}
	if (plan->count >= ARRAY_SIZE(plan->pending))
		return -E2BIG;
	ret = render_lookup_sync(f, token, &mapped, &address);
	if (ret)
		return ret;
	p = &plan->pending[plan->count++];
	p->mapped = mapped;
	p->token = token;
	p->address = address;
	p->read_after = p->read_before = READ_ONCE(p->mapped->read_pending);
	p->write_after = p->write_before = READ_ONCE(p->mapped->write_pending);
	*result = p;
	return 0;
}

static void render_snapshot(const struct gma_sgx_pending *p, struct sgx545_device_sync *sync)
{
	sync->read_address = p->address + offsetof(struct sgx545_sync_data32, read_complete);
	sync->write_address = p->address + offsetof(struct sgx545_sync_data32, write_complete);
	sync->read_pending = p->read_after;
	sync->write_pending = p->write_after;
}

static int render_queue_sync(struct gma_sgx_file *f, struct gma_sgx_render_plan *plan,
		u32 token, bool transfer, struct sgx545_queue_sync *sync)
{
	struct gma_sgx_pending *p;
	struct sgx545_device_sync sample;
	int ret;

	if (!token)
		return 0;
	ret = render_pending(f, plan, token, &p);
	if (ret)
		return ret;
	render_snapshot(p, &sample);
	sync->write_address = sample.write_address;
	sync->read_address = sample.read_address;
	sync->read_pending = sample.read_pending;
	sync->write_pending = sample.write_pending;
	if (transfer)
		p->write_after++;
	else
		p->read_after++;
	return 0;
}

static int render_ta(struct gma_sgx_file *f, const struct sgx545_submission *input,
		     struct gma_sgx_render_plan *plan)
{
	const struct sgx545_kick32 *k = &input->kick;
	struct sgx545_ta_shared *ta = &plan->ta;
	struct gma_sgx_pending *p;
	u32 i;
	int ret;

	ret = render_memory(f, k->ccb, k->offset, sizeof(*ta), &plan->shared);
	if (ret)
		return ret;
	memcpy(plan->data, k->data, sizeof(plan->data));
	if (k->ta3d_sync) {
		ret = render_pending(f, plan, k->ta3d_sync, &p);
		if (ret)
			return ret;
		ta->dependency.write_address = p->address + offsetof(struct sgx545_sync_data32, write_complete);
		ta->dependency.write_pending = p->write_after;
		p->write_after += k->dependency;
	}
	ret = render_queue_sync(f, plan, k->ta_sync, false, &ta->ta_sync);
	if (!ret)
		ret = render_queue_sync(f, plan, k->d3_sync, false, &ta->d3_sync);
	if (ret)
		return ret;
	ta->ta_count = k->ta_count;
	ta->d3_count = k->d3_count;
	for (i = 0; i < k->ta_count + k->d3_count; i++) {
		const struct sgx545_update32 *v = i < k->ta_count ? &k->ta[i] : &k->d3[i - k->ta_count];

		if (!v->memory)
			return -ENOENT;
		ret = render_status(f, v->memory, v->status.address);
		if (ret)
			return ret;
		if (i < k->ta_count)
			ta->ta[i] = v->status;
		else
			ta->d3[i - k->ta_count] = v->status;
	}
	ta->src_count = k->src_count;
	for (i = 0; i < k->src_count; i++) {
		ret = render_pending(f, plan, k->src[i], &p);
		if (ret)
			return ret;
		render_snapshot(p, &ta->src[i]);
		p->read_after++;
	}
	if (k->dst_count) {
		u32 length = offsetof(struct sgx545_dst_list, dst) +
			k->dst_count * sizeof(struct sgx545_device_sync);

		if (k->dst_list == k->ccb)
			return -EINVAL;
		ret = render_memory(f, k->dst_list, 0, length, &plan->list);
		if (ret)
			return ret;
	}
	for (i = 0; i < k->dst_count; i++) {
		if (!input->dst[i])
			continue;
		ret = render_pending(f, plan, input->dst[i], &p);
		if (ret)
			return ret;
		if (k->first) {
			render_snapshot(p, &plan->destinations.dst[i]);
			p->write_after++;
		}
	}
	/* The access address belongs to the existing list. Only the count
	 * and the active entries may be replaced on first kick or resume. */
	if (k->first)
		plan->destinations.count = k->dst_count;
	return 0;
}

static int render_transfer(struct gma_sgx_file *f, const struct sgx545_transfer32 *t,
			   struct gma_sgx_render_plan *plan)
{
	struct sgx545_transfer_shared *transfer = &plan->transfer;
	struct gma_sgx_pending *sources[5], *dest = NULL, *p;
	u32 i, j;
	int ret;

	ret = render_memory(f, t->ccb, t->offset, sizeof(*transfer), &plan->shared);
	if (ret)
		return ret;
	plan->data[1] = t->hw_address;
	/* Sample the client-supplied status area once. Counts and addresses
	 * used below are entirely in private memory. */
	transfer->status_count = READ_ONCE(((struct sgx545_transfer_shared *)plan->shared)->status_count);
	if (transfer->status_count > ARRAY_SIZE(transfer->status))
		return -EINVAL;
	memcpy(transfer->status, (unsigned char *)plan->shared +
	       offsetof(struct sgx545_transfer_shared, status),
	       transfer->status_count * sizeof(transfer->status[0]));
	for (i = 0; i < transfer->status_count; i++) {
		ret = render_status(f, 0, transfer->status[i].address);
		if (ret)
			return ret;
	}
	ret = render_queue_sync(f, plan, t->ta_sync, true, &transfer->ta_sync);
	if (!ret)
		ret = render_queue_sync(f, plan, t->d3_sync, true, &transfer->d3_sync);
	if (ret)
		return ret;
	/* A self-copy samples both directions before either pending value
	 * advances. Repeated handles in each direction count only once. */
	for (i = 0; i < t->src_count; i++) {
		ret = render_pending(f, plan, t->src[i], &p);
		if (ret)
			return ret;
		for (j = 0; j < transfer->src_count; j++)
			if (sources[j] == p)
				break;
		if (j == transfer->src_count) {
			sources[j] = p;
			render_snapshot(p, &transfer->src[j]);
			transfer->src_count++;
		}
	}
	for (i = 0; i < t->dst_count; i++) {
		ret = render_pending(f, plan, t->dst[i], &p);
		if (ret)
			return ret;
		if (dest && dest != p)
			return -E2BIG;
		dest = p;
	}
	if (dest) {
		render_snapshot(dest, &transfer->dst[0]);
		transfer->dst_count = 1;
		dest->write_after++;
	}
	for (i = 0; i < transfer->src_count; i++)
		sources[i]->read_after++;
	return 0;
}

static int render_prepare(struct gma_sgx_file *f, u32 command,
			  const struct sgx545_submission *input, struct gma_sgx_render_plan *plan)
{
	struct gma_sgx_device_allocation *a;
	bool ta = command == SGX545_CMD_KICK;
	u32 address = ta ? input->kick.data[1] : input->transfer.hw_address;
	u32 registration = ta ? SGX545_CMD_REGISTER_RENDER : SGX545_CMD_REGISTER_TRANSFER;

	if (f->info_dirty || !f->memory_context)
		return -EIO;
	for (a = f->hw_contexts; a; a = a->next)
		if (a->registration == registration && a->binding.address == address)
			break;
	if (!a || !a->bm || !a->binding.live)
		return -ENOENT;
	plan->hw = a;
	return ta ? render_ta(f, input, plan) : render_transfer(f, &input->transfer, plan);
}

/* The native publisher has reserved an empty ring slot. Check the mapped
 * counters before the first write. There must be no partial rollback once
 * the READY bit or the new CCB write offset can be observed. */
static int render_commit(void *opaque)
{
	struct gma_sgx_render_plan *plan = opaque;
	struct gma_sgx_device_allocation *hw = plan->hw;
	u32 i;

	for (i = 0; i < plan->count; i++) {
		struct gma_sgx_pending *p = &plan->pending[i];

		if (READ_ONCE(p->mapped->read_pending) != p->read_before ||
		    READ_ONCE(p->mapped->write_pending) != p->write_before)
			return -EAGAIN;
	}
	WRITE_ONCE(hw->fence[0], 0);
	WRITE_ONCE(hw->fence[1], 0);
	for (i = 0; i < plan->count; i++) {
		struct gma_sgx_pending *p = &plan->pending[i];

		if (p->read_after != p->read_before)
			WRITE_ONCE(p->mapped->read_pending, p->read_after);
		if (p->write_after != p->write_before)
			WRITE_ONCE(p->mapped->write_pending, p->write_after);
	}
	if (hw->registration == SGX545_CMD_REGISTER_RENDER) {
		struct sgx545_ta_shared *shared = plan->shared;

		if (plan->destinations.count) {
			/* The legacy list may only have room for the active entries. */
			u32 *words = plan->list;

			words[1] = plan->destinations.count;
			memcpy(words + 2, plan->destinations.dst,
			       plan->destinations.count * sizeof(struct sgx545_device_sync));
		}
		memcpy(shared, &plan->ta, sizeof(plan->ta));
		wmb();
		WRITE_ONCE(shared->control, 1); /* SGXMKIF_CMDTA_CTRLFLAGS_READY */
	} else {
		memcpy(plan->shared, &plan->transfer, sizeof(plan->transfer));
	}
	wmb();
	return 0;
}

static int render_execute(struct gma_sgx_file *f, struct gma_sgx_render_plan *plan, bool last)
{
	struct gma_sgx_device_allocation *hw = plan->hw;
	struct sgx545_status32 fence = {hw->fence_address, 1};
	struct gma_sgx_job job = {
		.fence = hw->fence, .fence_count = 1, .commit = render_commit, .plan = plan,
	};
	int ret;

	if (!f->live_client || !render_available(f))
		return -EOPNOTSUPP;
	memcpy(job.data, plan->data, sizeof(job.data));
	if (hw->registration == SGX545_CMD_REGISTER_RENDER) {
		struct sgx545_ta_shared *ta = &plan->ta;

		if (ta->ta_count >= ARRAY_SIZE(ta->ta) || (last && ta->d3_count >= ARRAY_SIZE(ta->d3)))
			return -ENOSPC;
		job.type = GMA_SGX_JOB_TA;
		ta->ta[ta->ta_count++] = fence;
		if (last) {
			fence.address += sizeof(u32);
			ta->d3[ta->d3_count++] = fence;
			job.fence_count = 2;
		}
	} else {
		struct sgx545_transfer_shared *transfer = &plan->transfer;

		if (transfer->status_count >= ARRAY_SIZE(transfer->status))
			return -ENOSPC;
		job.type = GMA_SGX_JOB_TRANSFER;
		transfer->status[transfer->status_count++] = fence;
	}
	ret = gma_sgx_live_execute(f->bridge->stage->live, &job);
	if (job.sequence)
		hw->submitted = true;
	if (!ret) {
		struct gma_sgx_bridge *b = f->bridge;

		/* One notification per completed job. Neither command publication
		 * nor firmware consumption alone can wake a successful waiter. */
		WRITE_ONCE(b->event_sequence, b->event_sequence + 1);
		wake_up_interruptible_all(&b->event_wait);
	}
	if (!ret && job.type == GMA_SGX_JOB_TA)
		hw->scene_limit = last ? 0 : f->bridge->next_token;
	return ret;
}

static int backend_submit(void *ctx, u32 command, const struct sgx545_submission *input)
{
	struct gma_sgx_render_plan *plan;
	int ret;

	plan = kzalloc(sizeof(*plan), GFP_KERNEL);
	if (!plan)
		return -ENOMEM;
	ret = render_prepare(ctx, command, input, plan);
	if (!ret)
		ret = render_execute(ctx, plan, command == SGX545_CMD_KICK && input->kick.last);
	kfree(plan);
	return ret;
}
