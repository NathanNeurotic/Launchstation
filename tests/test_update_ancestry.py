"""Exercise the actual updater comparison/confirmation code with mocked GitHub responses.

This covers stale, current, newer, divergent, malformed and unreachable releases.
It is a host-side regression test, not an HTTPS or console integration test.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = (root / "src/dash_tools.c").read_text()


def function(signature):
    start = src.index(signature)
    pos = src.index("{", start) + 1
    depth = 1
    while depth:
        depth += (src[pos] == "{") - (src[pos] == "}")
        pos += 1
    return src[start:pos] + "\n"


sources = "".join(function(signature) for signature in (
    "static int releaseJsonString(",
    "static int releaseAssetDigest(",
    "static int updateIsCommitId(",
    "static int updateCommitRelation(",
)) + src[src.index("typedef struct {\n\tint kind;"):src.index("static void updateJobRun(")] + "".join(
    function(signature) for signature in (
    "static void updateJobRun(",
    "static int updateRun(",
    "static void updateCheckMessage(",
    "static int updateCheckConfirm(",
    "void dashToolsCheckUpdates(void)\n{",
))
enums = src[src.index("enum { UPDATE_RELATION_UNKNOWN"):src.index("static int updateIsCommitId(")]

program = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MAX_PATH 256
#define GIT_HASH "e70d903"
#define SELF_UPDATE_ASSET "APP_LAUNCHSTATION.psu"
#define SELF_UPDATE_TAG "latest"
#define DI_CHECK 1
#define DI_WARNING 2
typedef struct {
    int status;
    char *body;
    int body_len;
} CloudHttpResponse;
static char comparison[32] = "ahead";
static char release_target[80] = "51e1e0c7bc1efcb5b51c6cc9de056ee858694a03";
static const char *last_title;
static int requests, compares, confirmations, installs, launches, loading_begins, loading_ends;
static int fail_tls_clock, clock_syncs, clock_sync_ok = 1;
static int response_status = 200, confirm_answer = 1, confirm_launch = 1;
static int dashClockSyncInternet(char *out, int cap) {
    clock_syncs++;
    if (clock_sync_ok) {
        snprintf(out, cap, "synchronized");
        return 1;
    }
    snprintf(out, cap, "sync failed");
    return 0;
}
static int launchstationUpdateCaPath(char *path, int n) {
    snprintf(path,n,"ca.pem");
    return 1;
}
static int ensureDashboardIpNetworkReady(void) { return 1; }
static int dashWorkerAwaitAll(const char *title) { (void)title; return 1; }
static void filerRootMcPollIdle(void) {}
static const char *dashboardIpNetworkError(void) { return "network error"; }
static void dashLoadingBegin(const char *s) { (void)s; loading_begins++; }
static void dashLoadingEnd(void) { loading_ends++; }
static __attribute__((unused)) void dashLoadingSetCancel(int cancelable) { (void)cancelable; }
typedef struct { char path[MAX_PATH], title[64]; } DashApp;
static __attribute__((unused)) const char *wleBootElfPath(void) { return "mc0:/APP_LAUNCHSTATION/BOOT.ELF"; }
static __attribute__((unused)) void dashStrCopy(char *out, const char *in, int size) { snprintf(out,size,"%s",in); }
static __attribute__((unused)) void dashLaunchApp(const DashApp *app,int flags) {
    (void)flags;assert(strstr(app->path,"BOOT.ELF"));launches++;
}
/* The worker runs the job straight away; the wait then returns at once. */
static int dashWorkerSubmit(const char *l,int f,void (*run)(void *),void (*done)(void *),void *a) {
    (void)l;(void)f;(void)done;run(a);return 1;
}
static int dashWorkerAwait(int id,const char *title,int cancelable) {
    (void)title;assert(id==1 && !cancelable);return 1;
}
static void dashModalMessage(int kind,const char *title,const char *body,const char *detail) {
    (void)kind;(void)body;(void)detail;
    last_title=title;
}
static int dashModalConfirm(const char *title,const char *body,const char *action,int danger) {
    (void)title;(void)body;(void)action;(void)danger;
    confirmations++;
    return confirmations == 2 && confirm_answer ? confirm_launch : confirm_answer;
}
static int selfUpdateInstall(const char *ca,const char *digest,int package_bytes,char *result,int cap) {
    (void)ca;(void)digest;assert(package_bytes==2234368);
    installs++;
    snprintf(result,cap,"installed");
    return 0;
}
static int cloudHttpRequest(const char *method,const char *host,const char *path,
                            const char *headers,const void *body,int body_len,
                            const char *ca,CloudHttpResponse *out,char *err,int err_size) {
    char json[512];
    (void)headers;(void)body;(void)body_len;(void)ca;(void)err;(void)err_size;
    assert(!strcmp(method,"GET") && !strcmp(host,"api.github.com"));
    requests++;
    if (fail_tls_clock > 0) {
        fail_tls_clock--;
        snprintf(err, err_size, "TLS certificate date check failed for %.80s; verify the PS2 date and time", host);
        out->status = 0;
        return -1;
    }
    if (strstr(path,"/compare/")) {
        compares++;
        assert(strstr(path,"?per_page=1&page=2"));
        assert(strstr(path,"/compare/e70d903..."));
        snprintf(json,sizeof(json),"{\"status\":\"%s\"}",comparison);
        out->status=response_status;
    } else {
        assert(strstr(path,"/releases/tags/latest"));
        snprintf(json,sizeof(json),"{\"target_commitish\":\"%s\",\"assets\":[{\"name\":\"APP_LAUNCHSTATION.psu\",\"size\": 2234368,\"digest\":\"sha256:%064d\"}]}",
                 release_target,0);
        out->status=200;
    }
    out->body=malloc(strlen(json)+1);
    assert(out->body != NULL);
    strcpy(out->body,json);
    out->body_len=(int)strlen(json);
    return 0;
}
static void cloudHttpResponseFree(CloudHttpResponse *r) {
    free(r->body);r->body=NULL;
}
'''
program += enums + sources
program += r'''
static void reset(const char *status,const char *release,int code) {
    requests=compares=confirmations=installs=launches=clock_syncs=fail_tls_clock=0;
    clock_sync_ok=1;
    loading_begins=loading_ends=0;
    confirm_answer=confirm_launch=1;
    last_title=NULL;
    snprintf(comparison,sizeof(comparison),"%s",status);
    snprintf(release_target,sizeof(release_target),"%s",release);
    response_status=code;
}
int main(void) {
    const char *old="51e1e0c7bc1efcb5b51c6cc9de056ee858694a03";
    reset("ahead",old,200);
    dashToolsCheckUpdates();
    assert(compares==1 && requests==2 && confirmations==2 && installs==1 && launches==1);
    assert(loading_begins==2 && loading_ends==2);
    /* Not newer: the user is asked, and only a yes downloads it again. */
    reset("behind",old,200);
    confirm_answer=0;
    dashToolsCheckUpdates();
    assert(compares==1 && confirmations==1 && installs==0);
    reset("behind",old,200);
    dashToolsCheckUpdates();
    assert(compares==1 && confirmations==2 && installs==1 && launches==1);
    reset("identical",old,200);
    dashToolsCheckUpdates();
    assert(compares==1 && confirmations==2 && installs==1 && launches==1);
    reset("diverged",old,200);
    dashToolsCheckUpdates();
    assert(compares==1 && confirmations==0 && installs==0);
    assert(!strcmp(last_title,"Release is on another commit history"));
    reset("unrecognized",old,200);
    dashToolsCheckUpdates();
    assert(!strcmp(last_title,"Could not verify update order") && installs==0);
    reset("ahead",old,404);
    dashToolsCheckUpdates();
    assert(!strcmp(last_title,"Could not verify update order") && installs==0);
    reset("ahead","not-a-commit",200);
    dashToolsCheckUpdates();
    assert(compares==0 && confirmations==0 && installs==0);
    reset("ahead","e70d903c7811a1b95b95771fa6fd813f48f5ecd4",200);
    confirm_answer=0;
    dashToolsCheckUpdates();
    assert(compares==0 && confirmations==1 && installs==0);
    reset("ahead","e70d903c7811a1b95b95771fa6fd813f48f5ecd4",200);
    dashToolsCheckUpdates();
    assert(compares==0 && confirmations==2 && installs==1 && launches==1);
    reset("ahead",old,200);
    confirm_launch=0;
    dashToolsCheckUpdates();
    assert(confirmations==2 && installs==1 && launches==0);
    assert(loading_begins==2 && loading_ends==2);
    /* Bad PS2 clock on first TLS check auto-syncs via SNTP and retries once. */
    reset("ahead",old,200);
    fail_tls_clock=1;
    dashToolsCheckUpdates();
    assert(clock_syncs==1 && requests==3 && compares==1 && installs==1);
    reset("ahead",old,200);
    fail_tls_clock=1; clock_sync_ok=0;
    dashToolsCheckUpdates();
    assert(clock_syncs==1 && requests==1 && installs==0 && !strcmp(last_title,"Update check failed"));
    assert(!updateIsCommitId("local") && !updateIsCommitId("../malformed"));
    assert(updateIsCommitId("e70d903"));
    puts("PASS: updater installs a proven descendant, re-downloads a same or older release only when asked, and blocks divergent/unknown builds");
}
'''
compiler=shutil.which("gcc") or shutil.which("clang")
assert compiler, "Host C compiler required"
with tempfile.TemporaryDirectory(prefix="launchstation-update-order-") as temp:
    path=Path(temp)/"check.c"
    binary=Path(temp)/"check"
    path.write_text(program)
    subprocess.run([compiler,"-std=c11","-Wall","-Wextra","-Werror",
                    str(path),"-o",str(binary)],check=True)
    subprocess.run([str(binary)],check=True,timeout=5)
