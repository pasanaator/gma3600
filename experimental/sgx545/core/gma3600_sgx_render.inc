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

static int render_pending(struct gma_sgx_file *f, struct gma_sgx_render_plan *plan,
			  u32 token, struct gma_sgx_pending **result)
{
	struct gma_sgx_device_allocation *a;
	struct gma_sgx_pending *p;
	void *linear;
	u32 bytes, i;
	int ret;

	for (i = 0; i < plan->count; i++)
		if (plan->pending[i].token == token) {
			*result = &plan->pending[i];
			return 0;
		}
	if (plan->count >= ARRAY_SIZE(plan->pending))
		return -E2BIG;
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
	p = &plan->pending[plan->count++];
	p->mapped = linear;
	p->token = token;
	p->address = a->sync->binding.address;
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
	return ta ? render_ta(f, input, plan) : render_transfer(f, &input->transfer, plan);
}

static int backend_submit(void *ctx, u32 command, const struct sgx545_submission *input)
{
	struct gma_sgx_render_plan *plan;
	int ret;

	plan = kzalloc(sizeof(*plan), GFP_KERNEL);
	if (!plan)
		return -ENOMEM;
	ret = render_prepare(ctx, command, input, plan);
	/* No publication until the live runtime owns a client queue and
	 * can retire the referenced mappings after firmware completion. */
	kfree(plan);
	return ret ? ret : -EOPNOTSUPP;
}
