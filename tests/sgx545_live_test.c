// SPDX-License-Identifier: GPL-2.0-only
/* Actual live provider and boot controller. Only hardware/platform/native
 * boundaries are mocked; actual native bodies have separate source tests. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "gma3600_sgx_live.h"
#include "gma3600_sgx_live_policy.h"
#include "fixtures/sgx545_boot_capture.h"
static struct gma_sgx_live live;
static struct task_struct task={1}, other={2};
struct task_struct *test_current=&task;
int test_in_interrupt;
static uint32_t registers_[4096];
static uint64_t clock_us;
static int info_skip_sw, info_missing_ddk;
static int info_pending, info_error, info_mismatch, info_started, info_kicks, info_fault, info_bad_kick, stalled;
static int job_pending, job_reject, job_fault, job_lost, job_timeout;
static unsigned job_polls;
static unsigned held, sealed, writes, reads, arms, resets, published, polls, releases, seals;
static int fail_seal, fail_prepare, fail_arm, never_complete, fault_on_kick, gone, lose_device, bad_native, exhaust_native, wrong_base, allones, dead_reads;
int gma3600_sgx_native_job_begin(void *runtime,struct gma_sgx_job *job,__u32 *kick)
{
    assert(runtime==&task && live.info.complete && sealed);
    if(job_reject) return -EINVAL;
    job->sequence=live.issued+2;
    *kick=0xac8;
    return 0;
}
int gma3600_sgx_native_job_poll(void *runtime,const struct gma_sgx_job *job)
{
    assert(runtime==&task && job->sequence==live.issued+1);
    job_polls++;
    if(job_lost) gone=1;
    if(job_fault) registers_[0xc04/4]=1;
    if(job_timeout || job_pending-- > 0) return -EAGAIN;
    return 0;
}
uint64_t ktime_get_ns(void) { return clock_us*1000; }
void usleep_range(unsigned low, unsigned high) { assert(high>=low);if(!stalled)clock_us+=low; }
void wmb(void) { __sync_synchronize(); }
static unsigned offset_of(const void *p)
{ assert((uintptr_t)p >= (uintptr_t)registers_ && (uintptr_t)p < (uintptr_t)registers_+sizeof(registers_));return (uintptr_t)p-(uintptr_t)registers_; }
uint32_t readl(const void *p) { assert(!gone && held && sealed);assert(!dead_reads);reads++;if(allones && published && offset_of(p)==0xc04){dead_reads=1;return ~0U;}return registers_[offset_of(p)/4]; }
void writel(uint32_t value, void *p)
{
    unsigned offset=offset_of(p);
    assert(!gone && !dead_reads && held && sealed && arms);writes++;
    assert(offset!=0x130 || !value);assert(offset!=0x110 || !value);
    registers_[offset/4]=value;
    if(offset==0xac8) { assert(info_started);info_kicks++; if(info_fault)registers_[0xc04/4]=1; }
    if(offset==GMA_SGX_BOOT_KICK2) {
        assert(published && resets);
        if(fault_on_kick) { registers_[0xc04/4]=1;registers_[0xc08/4]=0xcafebabe; }
    }
}
int gma3600_sgx_owner_hardware(void *id, void **base)
{ assert(id==&live && held);if(gone)return -ENODEV;*base=registers_;return 0; }
int gma3600_sgx_owner_seal(void *id)
{ assert(id==&live && held && !sealed);seals++;if(fail_seal)return -EBUSY;sealed=1;return 0; }
int gma3600_sgx_native_live_prepare(void *runtime,void *base,struct gma_sgx_live_roots *r)
{ assert(runtime==&task && base==registers_ && held);*r=(struct gma_sgx_live_roots){0x12345000,0x22345000,0xc70,15,0};return fail_prepare ? -EINVAL : 0; }
int gma3600_sgx_native_live_arm(void *runtime)
{ assert(runtime==&task && sealed && !writes);arms++;return fail_arm ? -EINVAL : 0; }
int gma3600_sgx_native_live_reset(void *runtime,__u32 *pvr_error)
{
    unsigned value=0,i;
    assert(runtime==&task && sealed && arms);resets++;*pvr_error=0;
    assert(gma3600_sgx_live_write(registers_,0x80,0x3f)==1);
    assert(gma3600_sgx_live_write(registers_,0xc84,live.roots.reset_pd)==1);
    assert(gma3600_sgx_live_write(registers_,0xc70,live.roots.kernel_pd)==1);
    assert(gma3600_sgx_live_write(registers_,0xc78,live.roots.bank)==1);
    assert(gma3600_sgx_live_read(registers_,0xc04,&value)==1 && !value);
    test_current=&other;assert(!gma3600_sgx_live_write(registers_,0x80,0x3f));test_current=&task;
    test_in_interrupt=1;assert(!gma3600_sgx_live_write(registers_,0x80,0x3f));test_in_interrupt=0;
    if(wrong_base)assert(gma3600_sgx_live_write((char *)registers_+4,0x80,0x3f)==1);
    if(bad_native) assert(gma3600_sgx_live_write(registers_,0x7000,1)==1);
    if(exhaust_native)for(i=0;i<5000;i++)assert(gma3600_sgx_live_read(registers_,0xc04,&value)==1);
    assert(gma3600_sgx_live_write(registers_,0x80,0)==1);
    if(lose_device)gone=1;
    return 0;
}
int gma3600_sgx_native_live_publish(void *runtime)
{ assert(runtime==&task && sealed && resets);published++;return 0; }
int gma3600_sgx_native_live_status(void *runtime,__u32 *status)
{ assert(runtime==&task && sealed && published);polls++;*status=never_complete ? 0 : 1;return 0; }
int gma3600_sgx_native_info_begin(void *runtime,__u32 *kick,__u32 command[8])
{ assert(runtime==&task && live.sealed && !info_started); if(info_error)return -EINVAL;info_started=1;*kick=info_bad_kick ? 0x900 : 0xac8;command[0]=0x173;command[3]=captured_memory[5].address;return 0; }
int gma3600_sgx_native_info_sample(void *runtime,struct gma_sgx_info_sample *out)
{
    unsigned i;
    assert(runtime==&task && info_started && info_kicks==1);
    if(info_pending)return -EAGAIN;
    memset(out,0,sizeof(*out));out->read=out->write=out->kicker=1;out->words[0]=3;
    out->words[1]=0x1000d;out->words[2]=0x1150000;out->words[5]=0x80;
    if (!info_missing_ddk) { out->words[3]=0x10711; out->words[4]=862890; }
    if (!info_skip_sw) out->words[6]=0x1000d;
    out->words[7]=captured_info.build_options;
    for(i=0;i<13;i++)out->words[8+i]=captured_info.struct_sizes[i];
    if(info_mismatch>=0)out->words[info_mismatch]^=1;
    return 0;
}
static int acquire(void *owner) { assert(owner==&task && !held);held=1;return 0; }
static int verify(void *owner) { assert(owner==&task && held);return 0; }
static int release(void *owner) { assert(owner==&task && held && !sealed);held=0;releases++;return 0; }
static const struct gma_sgx_live_owner_ops ops={acquire,verify,release};
static void setup(void)
{
    /* Independent mock power cycles; production exposes no unseal operation. */
    memset(&live,0,sizeof(live));memset(registers_,0,sizeof(registers_));clock_us=1000;
    held=sealed=writes=reads=arms=resets=published=polls=releases=seals=0;
    info_skip_sw=info_missing_ddk=0;
    info_pending=info_error=info_started=info_kicks=info_fault=info_bad_kick=stalled=0;info_mismatch=-1;
    job_polls=job_pending=job_reject=job_fault=job_lost=job_timeout=0;
    registers_[0x1c/4]=0x1150000;registers_[0x20/4]=0x1000d;
    fail_seal=fail_prepare=fail_arm=never_complete=fault_on_kick=gone=lose_device=bad_native=exhaust_native=wrong_base=allones=dead_reads=0;
}
static int start(void)
{ return gma_sgx_live_start(&live,&captured_info,captured_memory,15,&ops,&task,&live,&task); }
int main(void)
{
    unsigned before, value=77;
    setup();assert(!gma3600_sgx_live_read(registers_,0x80,&value) && value==77);
    assert(!start() && live.boot.state==GMA_SGX_BOOT_READY && live.boot.owned && live.sealed);
    assert(sealed && held && !releases && published && polls==1);
    assert(!gma3600_sgx_live_write(registers_,0x80,0)); /* Scoped reset ended. */
    assert(gma_sgx_boot_stop(&live.boot)==-EOPNOTSUPP && held && !releases);
    before=writes+reads;gma_sgx_live_detach(&live);
    assert(writes+reads==before && live.boot.owned && !live.attached);
    setup();fail_prepare=1;assert(start()==-EINVAL && !held && !writes && !sealed && releases==1);
    setup();fail_seal=1;assert(start()==-EBUSY && !held && !writes && !sealed && releases==1);
    setup();fail_arm=1;assert(start()==-EINVAL && held && sealed && !published && !releases);
    setup();never_complete=1;assert(start()==-ETIMEDOUT && held && sealed && !releases && live.boot.polls==10000);
    setup();fault_on_kick=1;assert(start()==-EIO && live.bif_fault==0xcafebabe && held && !releases);
    setup();bad_native=1;assert(start()==-EACCES && held && !published && !releases);
    setup();wrong_base=1;assert(start()==-EACCES && held && !published && !releases);
    setup();exhaust_native=1;assert(start()==-ETIMEDOUT && held && !published && !releases);
    setup();allones=1;assert(start()==-ENODEV && held && !releases && dead_reads);
    setup();lose_device=1;assert(start()==-ENODEV && held && !published && !releases);
    setup();assert(gma_sgx_live_info(&live)==-EACCES && !writes && !reads);
    assert(!start() && !gma_sgx_live_info(&live) && info_kicks==1 && live.info.complete && !live.info.mismatches);
    before=reads+writes;assert(gma_sgx_live_info(&live)==-EALREADY && before==reads+writes);
    assert(live.info.sample.words[3]==0x10711 && live.info.sample.words[4]==862890);
    gma_sgx_live_detach(&live);before=reads+writes;assert(gma_sgx_live_info(&live)==-EACCES && before==reads+writes);
    setup();assert(!start());info_error=1;assert(gma_sgx_live_info(&live)==-EINVAL && live.info.error==EINVAL && !info_kicks && held && !releases);
    setup();assert(!start());info_bad_kick=1;assert(gma_sgx_live_info(&live)==-EPROTO && !info_kicks && held && !releases);
    setup();assert(!start());info_pending=1;assert(gma_sgx_live_info(&live)==-ETIMEDOUT && live.info.polls==10000 && held && !releases);
    setup();assert(!start());info_pending=stalled=1;assert(gma_sgx_live_info(&live)==-ETIMEDOUT && live.info.polls==10000 && held && !releases);
    setup();assert(!start());info_fault=1;assert(gma_sgx_live_info(&live)==-EIO && info_kicks==1 && held && !releases);
    setup();assert(!start());info_skip_sw=1;
    assert(!gma_sgx_live_info(&live) && !live.info.sample.words[6]);
    setup();assert(!start());info_missing_ddk=1;
    assert(gma_sgx_live_info(&live)==-EPROTO && live.info.mismatches==4 && held && !releases);
    assert(!live.info.sample.words[3] && !live.info.sample.words[4]);
    for(unsigned i=1;i<=7;i++) {
        const unsigned masks[]={0,1,2,4,4,0,8,16};
        if (i==5) continue;
        setup();assert(!start());info_mismatch=i;
        assert(gma_sgx_live_info(&live)==-EPROTO && live.info.mismatches==masks[i]);
        assert(live.info.error==EPROTO && held && !releases);
        assert(gma_sgx_live_execute(&live,&(struct gma_sgx_job){0})==-EACCES && !live.issued);
    }
    for(unsigned i=8;i<21;i++) {
        setup();assert(!start());info_mismatch=i;
        assert(gma_sgx_live_info(&live)==-EPROTO && live.info.complete && live.info.mismatches==(1U<<i) && held && !releases);
    }
    setup();assert(!start());gone=1;before=writes+reads;assert(gma_sgx_live_info(&live)==-ENODEV && before==writes+reads && held && !releases);
    {
        struct gma_sgx_job job={.type=GMA_SGX_JOB_TA,.fence_count=2};
        setup();assert(!start());
        assert(gma_sgx_live_execute(&live,&job)==-EACCES && !live.issued);
        assert(!gma_sgx_live_info(&live));
        job_reject=1;
        assert(gma_sgx_live_execute(&live,&job)==-EINVAL && !live.job_error && !live.issued);
        job_reject=0;job_pending=3;
        assert(!gma_sgx_live_execute(&live,&job) && job_polls==4 && live.render_complete==1);
        job.fence_count=1;
        assert(!gma_sgx_live_execute(&live,&job) && live.ta_complete==2 && live.render_complete==1);
        job.type=GMA_SGX_JOB_TRANSFER;
        assert(!gma_sgx_live_execute(&live,&job) && live.transfer_complete==1);
        job.type=GMA_SGX_JOB_CLEAN_RENDER;
        assert(!gma_sgx_live_execute(&live,&job) && live.cleanup_complete==1 && live.issued==4);
        for(unsigned mode=0;mode<4;mode++){
            setup();assert(!start() && !gma_sgx_live_info(&live));
            job_fault=mode==0;job_lost=mode==1;job_timeout=mode>=2;stalled=mode==3;
            assert(gma_sgx_live_execute(&live,&job)==(job_fault?-EIO:job_lost?-ENODEV:-ETIMEDOUT));
            assert(held && sealed && !releases && live.issued==1 && !live.cleanup_complete);
            assert(live.job_error && live.boot.state==GMA_SGX_BOOT_QUARANTINED);
            assert(gma_sgx_live_execute(&live,&job)==-EACCES && live.issued==1);
        }
    }
    puts("SGX live provider tests passed: opt-in bridge boundary, seal-before-MMIO, thread/base/reset gate, status/fault/timeout, disconnect retention and lost-device containment (simulated hardware)");
    return 0;
}
