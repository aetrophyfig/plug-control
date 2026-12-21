/* Runs the engine against a fake Amazon. Records every request to build/requests.json so a Node
   script can compare them with what the real alexa-remote2 / alexa-cookie2 libraries send. */
#include "pc_engine.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

/* ---- fake platform ---- */
static uint64_t clock_ms = 1000000;
static double wall = 1766000000000.0;
static cJSON *reqlog;
static char files[8][2][60000];
static int nfiles;
static int fake_rand_seed = 1;

/* scenario switches */
static int sc_status_401_once = 0, sc_exchange_400 = 0, sc_preview_rate = 0, sc_states_401_once = 0, sc_net_down = 0;
static int mock_on[3] = { 1, 0, 0 }, sc_track_plugs = 0;   /* Exhaust, Fan, Heat Press as the fake Amazon sees them */
static int t_day = 20261221, t_min = 9 * 60;
static int sc_no_joint = 0;                    /* Amazon refuses requests with several volume steps */
static int sc_ae_vol = 42, sc_ae_muted = 0, sc_track_vol = 0;   /* the fake AE Trophy Alexa's volume; tracking = commands change it */
static int sc_np_only_group = 0, sc_np_none = 0, count_npcmd = 0;
static const char *sc_np_state = "PLAYING";   /* what the fake Echo group is doing */
static int sc_track_np = 0;                    /* tracking = play / pause commands change it */
static int sc_preview_refuse_n = 0, sc_np_refuse_n = 0, count_np = 0, count_art = 0, count_sess = 0, sc_sess_403 = 0;   /* refuse the next n commands */
static int count_exchange = 0, count_states = 0, count_preview = 0, count_register = 0, count_volread = 0;

static int file_idx(const char *n) { for (int i = 0; i < nfiles; i++) if (!strcmp(files[i][0], n)) return i; return -1; }
static int f_read(void *c, const char *n, sbuf *o) { int i = file_idx(n); if (i < 0) return 0; sb_adds(o, files[i][1]); return 1; }
static int f_write(void *c, const char *n, const char *d, size_t len) {
    int i = file_idx(n); if (i < 0) { i = nfiles++; strcpy(files[i][0], n); }
    memcpy(files[i][1], d, len); files[i][1][len] = 0; return 1;
}
static int f_del(void *c, const char *n) { int i = file_idx(n); if (i >= 0) files[i][0][0] = 0; return 1; }
static uint64_t f_mono(void *c) { return clock_ms; }
static double f_wall(void *c) { return wall; }
static void f_sleep(void *c, unsigned ms) { clock_ms += ms; }
static int f_rand(void *c, uint8_t *b, size_t n) { for (size_t i = 0; i < n; i++) b[i] = (uint8_t)(fake_rand_seed++ * 37 + 11); return 1; }
static void f_log(void *c, const char *l) { printf("    log: %s\n", l); }
static void f_local(void *c, int *day, int *min) { *day = t_day; *min = t_min; }

static const char *DEVICE_LIST =
"{\"data\":{\"endpoints\":{\"items\":["
"{\"endpointId\":\"amzn1.alexa.endpoint.fan\",\"id\":\"amzn1.alexa.endpoint.fan\",\"friendlyName\":\"Fan\",\"displayCategories\":{\"primary\":{\"value\":\"SMARTPLUG\"}},"
"\"legacyAppliance\":{\"applianceTypes\":[\"SMARTPLUG\"],\"friendlyName\":\"Fan\",\"entityId\":\"6a1b-fan\",\"actions\":[\"turnOn\",\"turnOff\"],\"capabilities\":[{\"interfaceName\":\"Alexa.PowerController\",\"properties\":{\"supported\":[{\"name\":\"powerState\"}]}}],\"applianceNetworkState\":{\"reachability\":\"REACHABLE\"}}},"
"{\"endpointId\":\"amzn1.alexa.endpoint.ios\",\"id\":\"amzn1.alexa.endpoint.ios\",\"friendlyName\":\"Robert's 7th iOS Device (MP3)\",\"displayCategories\":{\"primary\":{\"value\":\"ALEXA_VOICE_ENABLED\"}},"
"\"legacyAppliance\":{\"applianceTypes\":[],\"entityId\":\"bb40-ios\",\"actions\":[],\"capabilities\":[],\"applianceNetworkState\":{\"reachability\":\"REACHABLE\"}}},"
"{\"endpointId\":\"amzn1.alexa.endpoint.printer\",\"id\":\"amzn1.alexa.endpoint.printer\",\"friendlyName\":\"EPSON XP-330 Series\",\"displayCategories\":{\"primary\":{\"value\":\"PRINTER\"}},"
"\"legacyAppliance\":{\"applianceTypes\":[\"PRINTER\"],\"entityId\":\"8c98-printer\",\"actions\":[],\"capabilities\":[{\"interfaceName\":\"Alexa.Printer\"}],\"applianceNetworkState\":{\"reachability\":\"REACHABLE\"}}},"
"{\"endpointId\":\"amzn1.alexa.endpoint.bulb\",\"id\":\"amzn1.alexa.endpoint.bulb\",\"friendlyName\":\"Death Bulb\",\"displayCategories\":{\"primary\":{\"value\":\"LIGHT\"}},"
"\"legacyAppliance\":{\"applianceTypes\":[\"LIGHT\"],\"entityId\":\"c26a-bulb\",\"actions\":[\"turnOn\",\"turnOff\",\"setBrightness\"],\"capabilities\":[{\"interfaceName\":\"Alexa.PowerController\"}],\"applianceNetworkState\":{\"reachability\":\"REACHABLE\"}}},"
"{\"endpointId\":\"amzn1.alexa.endpoint.press\",\"id\":\"amzn1.alexa.endpoint.press\",\"friendlyName\":\"Heat Press\",\"displayCategories\":{\"primary\":{\"value\":\"SMARTPLUG\"}},"
"\"legacyAppliance\":{\"applianceTypes\":[\"SMARTPLUG\"],\"entityId\":\"b9f8-press\",\"actions\":[\"turnOn\",\"turnOff\"],\"capabilities\":[{\"interfaceName\":\"Alexa.PowerController\"}],\"applianceNetworkState\":{\"reachability\":\"REACHABLE\"}}},"
"{\"endpointId\":\"amzn1.alexa.endpoint.morning\",\"id\":\"amzn1.alexa.endpoint.morning\",\"friendlyName\":\"Morning\",\"displayCategories\":{\"primary\":{\"value\":\"SCENE_TRIGGER\"}},"
"\"legacyAppliance\":{\"applianceTypes\":[\"SCENE_TRIGGER\"],\"entityId\":\"8298-morning\",\"actions\":[],\"capabilities\":[{\"interfaceName\":\"Alexa.SceneController\"}],\"applianceNetworkState\":{\"reachability\":\"REACHABLE\"}}},"
"{\"endpointId\":\"amzn1.alexa.endpoint.echo\",\"id\":\"amzn1.alexa.endpoint.echo\",\"friendlyName\":\"AE Trophy Alexa\",\"displayCategories\":{\"primary\":{\"value\":\"ALEXA_VOICE_ENABLED\"}},"
"\"legacyAppliance\":{\"applianceTypes\":[\"ALEXA_VOICE_ENABLED\"],\"entityId\":\"2065-echo\",\"actions\":[\"turnOn\"],\"capabilities\":[{\"interfaceName\":\"Alexa.PowerController\"}],\"applianceNetworkState\":{\"reachability\":\"REACHABLE\"}}},"
"{\"endpointId\":\"amzn1.alexa.endpoint.exhaust\",\"id\":\"amzn1.alexa.endpoint.exhaust\",\"friendlyName\":\"Exhaust\",\"displayCategories\":{\"primary\":{\"value\":\"SMARTPLUG\"}},"
"\"legacyAppliance\":{\"applianceTypes\":[\"SMARTPLUG\"],\"entityId\":\"1e70-exhaust\",\"actions\":[\"turnOn\",\"turnOff\"],\"capabilities\":[{\"interfaceName\":\"Alexa.PowerController\"}],\"applianceNetworkState\":{\"reachability\":\"REACHABLE\"}}}"
"]}}}";

static const char *ECHO_LIST =
"{\"devices\":["
"{\"accountName\":\"Robert's 7th iOS Device (MP3)\",\"deviceFamily\":\"VOX\",\"serialNumber\":\"IOS1\",\"deviceType\":\"A2IVLV5VM2W81\",\"deviceOwnerCustomerId\":\"CUST\",\"online\":true,\"capabilities\":[\"MICROPHONE\"]},"
"{\"accountName\":\"Robert's Echo Dot\",\"deviceFamily\":\"ECHO\",\"serialNumber\":\"G090ROBERT\",\"deviceType\":\"A32DOYMUN6DTXA\",\"deviceOwnerCustomerId\":\"CUST\",\"online\":true,\"capabilities\":[\"MICROPHONE\"]},"
"{\"accountName\":\"AE Trophy Alexa\",\"deviceFamily\":\"ECHO\",\"serialNumber\":\"G0AETROPHY\",\"deviceType\":\"A4ZXE0RM7LQ7A\",\"deviceOwnerCustomerId\":\"A23Y60CW3B5VIM\",\"online\":true,\"capabilities\":[\"MICROPHONE\"]},"
"{\"accountName\":\"Ally's Echo\",\"deviceFamily\":\"ECHO\",\"serialNumber\":\"G0ALLY\",\"deviceType\":\"A4ZXE0RM7LQ7A\",\"deviceOwnerCustomerId\":\"CUST\",\"online\":false,\"capabilities\":[\"MICROPHONE\"]}"
"]}";

static void setbody(pc_http_resp *rs, int st, const char *b) { rs->status = st; sb_adds(&rs->body, b); if (!rs->body.data) sb_add(&rs->body, "", 0); }

static int f_http(void *c, const pc_http_req *rq, pc_http_resp *rs) {
    cJSON *r = cJSON_CreateObject(), *h = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "method", rq->method);
    cJSON_AddStringToObject(r, "host", rq->host);
    cJSON_AddStringToObject(r, "path", rq->path);
    for (int i = 0; i < rq->nh; i++) cJSON_AddStringToObject(h, rq->hn[i], rq->hv[i]);
    cJSON_AddItemToObject(r, "headers", h);
    if (rq->body) cJSON_AddStringToObject(r, "body", rq->body);
    cJSON_AddItemToArray(reqlog, r);
    if (sc_net_down) return 0;
    const char *p = rq->path, *host = rq->host;
    if (!strcmp(p, "/ap/exchangetoken/cookies")) {
        count_exchange++;
        if (sc_exchange_400) { setbody(rs, 400, "{\"response\":{\"error\":{\"code\":\"InvalidToken\",\"message\":\"bad\"}}}"); return 1; }
        pc_resp_add_setcookie(rs, "session-id-time=2082787201l; Domain=.amazon.com; Expires=Tue, 01-Jan-2036 08:00:01 GMT; Path=/");
        setbody(rs, 200, "{\"response\":{\"tokens\":{\"cookies\":{\".amazon.com\":["
                          "{\"Name\":\"session-id\",\"Value\":\"NEWSID\"},{\"Name\":\"at-main\",\"Value\":\"Atza|NEWAT\"},{\"Name\":\"ubid-main\",\"Value\":\"UB%2FX\"}]}}}}");
        return 1;
    }
    if (!strcmp(host, "alexa.amazon.com") && !strcmp(p, "/api/language")) {
        pc_resp_add_setcookie(rs, "csrf=777; Domain=.amazon.com; Path=/");
        setbody(rs, 200, "{\"language\":\"en-US\"}");
        return 1;
    }
    if (!strcmp(p, "/api/customer-status")) {
        if (sc_status_401_once) { sc_status_401_once = 0; setbody(rs, 401, ""); return 1; }
        setbody(rs, 200, "{}"); return 1;
    }
    if (!strcmp(p, "/api/endpoints")) { setbody(rs, 200, "{\"websiteApiUrl\":\"https://na-api-alexa.amazon.com\",\"alexaApiUrl\":\"https://api.amazonalexa.com\"}"); return 1; }
    if (!strcmp(p, "/nexus/v1/graphql") && strstr(rq->body, "query Endpoints")) { setbody(rs, 200, DEVICE_LIST); return 1; }
    if (!strcmp(p, "/nexus/v1/graphql") && strstr(rq->body, "PlugStates")) {
        count_states++;
        if (sc_states_401_once) { sc_states_401_once = 0; setbody(rs, 401, ""); return 1; }
        /* answer for each endpoint asked for, in the order asked */
        sbuf sb; sb_init(&sb); sb_adds(&sb, "{\"data\":{");
        const char *q = rq->body; int k = 0;
        while ((q = strstr(q, "endpoint(id: \\\"")) != NULL) {
            q += strlen("endpoint(id: \\\"");
            char id[96]; int n = 0;
            while (*q && *q != '\\' && n < 95) id[n++] = *q++;
            id[n] = 0;
            if (k) sb_adds(&sb, ",");
            char item[400];
            int st = strstr(id, "exhaust") ? mock_on[0] : strstr(id, "fan") ? mock_on[1] : strstr(id, "press") ? mock_on[2] : -1;
            if (st < 0) snprintf(item, sizeof item, "\"e%d\":{\"features\":[{\"name\":\"connectivity\",\"properties\":[{\"name\":\"reachability\",\"__typename\":\"Reachability\",\"reachabilityStatusValue\":\"UNREACHABLE\"}]}]}", k);
            else snprintf(item, sizeof item, "\"e%d\":{\"features\":[{\"name\":\"power\",\"properties\":[{\"name\":\"powerState\",\"__typename\":\"Power\",\"powerStateValue\":\"%s\"}]}]}", k, st ? "ON" : "OFF");
            sb_adds(&sb, item);
            k++;
        }
        sb_adds(&sb, "}}");
        setbody(rs, 200, sb_str(&sb));
        sb_free(&sb);
        return 1;
    }
    if (!strncmp(p, "/api/devices-v2/device?cached=true&_=", 37)) { setbody(rs, 200, ECHO_LIST); return 1; }
    if (!strcmp(p, "/api/devices/deviceType/dsn/audio/v1/allDeviceVolumes")) {
        count_volread++;
        char vb[700];
        snprintf(vb, sizeof vb, "{\"volumes\":[{\"alertVolume\":null,\"deviceType\":\"A32DOYMUN6DTXA\",\"dsn\":\"G090ROBERT\",\"error\":null,\"speakerMuted\":false,\"speakerVolume\":10},"
                         "{\"alertVolume\":null,\"deviceType\":\"A4ZXE0RM7LQ7A\",\"dsn\":\"G0AETROPHY\",\"error\":null,\"speakerMuted\":%s,\"speakerVolume\":%d}]}", sc_ae_muted ? "true" : "false", sc_ae_vol);
        setbody(rs, 200, vb);
        return 1;
    }
    if (!strcmp(p, "/api/behaviors/preview")) {
        count_preview++;
        if (sc_preview_rate || sc_preview_refuse_n > 0) { if (sc_preview_refuse_n > 0) sc_preview_refuse_n--; setbody(rs, 429, "{\"message\":\"Too many requests. Try again in some time.\"}"); return 1; }
        if (sc_no_joint && rq->body && strstr(rq->body, "ParallelNode")) { setbody(rs, 400, "{\"message\":\"bad\"}"); return 1; }
        if (sc_track_plugs && rq->body) {                                    /* an accepted voice command switches the fake plug */
            static const char *nm[3] = { "exhaust", "fan", "heat press" };
            for (int i = 0; i < 3; i++) {
                char on_[64], off_[64];
                snprintf(on_, sizeof on_, "turn on %s\\\"", nm[i]); snprintf(off_, sizeof off_, "turn off %s\\\"", nm[i]);
                if (strstr(rq->body, on_)) mock_on[i] = 1;
                if (strstr(rq->body, off_)) mock_on[i] = 0;
            }
        }
        if (sc_track_vol && rq->body && strstr(rq->body, "G0AETROPHY")) {     /* an accepted volume command changes the fake Echo */
            const char *vp = strstr(rq->body, "\\\"value\\\":");
            if (vp) sc_ae_vol = atoi(vp + strlen("\\\"value\\\":"));
        }
        setbody(rs, 200, ""); return 1;
    }
    if (!strncmp(p, "/api/np/list-media-sessions?deviceSerialNumber=", 47)) {
        count_sess++;
        if (strcmp(host, "alexa.amazon.com") != 0) { setbody(rs, 404, ""); return 1; }
        if (sc_sess_403) { setbody(rs, 403, ""); return 1; }
        char sb[2000];
        snprintf(sb, sizeof sb, "{\"mediaSessionList\":[{\"endpointList\":[{\"id\":{\"deviceSerialNumber\":\"G0AETROPHY\",\"deviceType\":\"A4ZXE0RM7LQ7A\"}},{\"id\":{\"deviceSerialNumber\":\"G090ROBERT\",\"deviceType\":\"A32DOYMUN6DTXA\"}},{\"__type\":\"NPClusterEndpoint:x\",\"clusterType\":\"CUSTOMER_MRM\",\"id\":{\"deviceSerialNumber\":\"GROUP1\",\"deviceType\":\"A3C9PE6TNYLTCH\"},\"memberList\":[]}],"
                         "\"nowPlayingData\":{\"playerState\":\"%s\",\"infoText\":{\"title\":\"Song Title\",\"subText1\":\"The Artist\",\"subText2\":\"Album\"},"
                         "\"mainArt\":{\"largeUrl\":\"https://m.media-amazon.com/images/I/cover.jpg\",\"mediumUrl\":\"https://m.media-amazon.com/images/I/cover.jpg\"},"
                         "\"provider\":{\"providerName\":\"Amazon Music\"},\"transport\":{\"playPause\":\"ENABLED\",\"next\":\"ENABLED\",\"previous\":\"DISABLED\"}}},"
                         "{\"endpointList\":null}]}", sc_np_state);
        setbody(rs, 200, sb);
        return 1;
    }
    if (!strncmp(p, "/api/np/player?deviceSerialNumber=G0AETROPHY&deviceType=A4ZXE0RM7LQ7A&screenWidth=1392&_=", 88)) {
        count_np++;
        setbody(rs, 200, "{\"playerInfo\":{\"state\":\"PLAYING\",\"infoText\":{\"title\":\"Song Title\",\"subText1\":\"The Artist\",\"subText2\":\"Album\"},"
                         "\"mainArt\":{\"url\":\"https://m.media-amazon.com/images/I/cover.jpg\"},\"provider\":{\"providerName\":\"Amazon Music\"},"
                         "\"transport\":{\"playPause\":\"ENABLED\",\"next\":\"ENABLED\",\"previous\":\"DISABLED\"}}}");
        return 1;
    }
    if (!strncmp(p, "/api/np/player?deviceSerialNumber=G090ROBERT&", 45)) {
        count_np++;
        setbody(rs, 200, "{\"playerInfo\":{\"state\":null,\"infoText\":null,\"mainArt\":null,\"provider\":null,\"transport\":null}}");
        return 1;
    }
    if (!strncmp(p, "/api/np/command?", 16)) {
        count_npcmd++;
        if (sc_np_none || (sc_np_only_group && !strstr(p, "GROUP1"))) { setbody(rs, 400, "{\"message\":\"no session\"}"); return 1; }
        if (sc_np_refuse_n > 0) { sc_np_refuse_n--; setbody(rs, 429, ""); return 1; }
        if (sc_track_np && rq->body && strstr(rq->body, "PauseCommand")) sc_np_state = "PAUSED";
        if (sc_track_np && rq->body && strstr(rq->body, "PlayCommand")) sc_np_state = "PLAYING";
        setbody(rs, 200, ""); return 1;
    }
    if (!strcmp(host, "m.media-amazon.com") && !strcmp(p, "/images/I/cover.jpg")) {
        count_art++;
        setbody(rs, 200, "\xFF\xD8\xFF\xE0 fake jpeg bytes for the test"); return 1;
    }
    if (!strcmp(p, "/auth/register")) {
        count_register++;
        pc_resp_add_setcookie(rs, "frc=REGFRC; Path=/");
        setbody(rs, 200, "{\"response\":{\"success\":{\"tokens\":{\"bearer\":{\"access_token\":\"Atza|ACC\",\"refresh_token\":\"Atnr|NEWREFRESH\"},"
            "\"mac_dms\":{\"adp_token\":\"X\",\"device_private_key\":\"Y\"},\"website_cookies\":[{\"Name\":\"session-id\",\"Value\":\"REGSID\"},{\"Name\":\"x-main\",\"Value\":\"\\\"Q@W\\\"\"}]}}}}");
        return 1;
    }
    setbody(rs, 404, "not found");
    return 1;
}

static pc_engine *E;
static void run_all(void) {             /* run queued jobs, advancing the fake clock through gaps */
    pc_job j; uint64_t w;
    for (int guard = 0; guard < 200; guard++) {
        if (pc_next_job(E, &j, &w)) pc_run_job(E, &j);
        else if (w) clock_ms += w;
        else return;
    }
}
static void pump(void) {   /* run what is ready right now, without letting the clock move */
    pc_job j; uint64_t w;
    for (int guard = 0; guard < 50 && pc_next_job(E, &j, &w); guard++) pc_run_job(E, &j);
}
static const pc_plug *plug(const pc_model *m, const char *name) {
    for (int i = 0; i < m->nplugs; i++) if (!strcmp(m->plugs[i].name, name)) return &m->plugs[i];
    return NULL;
}
static const pc_echo *echo_of(const pc_model *m, const char *serial) {
    for (int i = 0; i < m->nechos; i++) if (!strcmp(m->echos[i].serial, serial)) return &m->echos[i];
    return NULL;
}
#define AEV (echo_of(&m, "G0AETROPHY"))
static cJSON *last_req(const char *path) {
    cJSON *r = NULL, *it;
    cJSON_ArrayForEach(it, reqlog) {
        cJSON *pth = cJSON_GetObjectItem(it, "path");
        if (pth && !strcmp(pth->valuestring, path)) r = it;
    }
    return r;
}
static void mark(const char *label) {
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "mark", label);
    cJSON_AddItemToArray(reqlog, m);
}

int main(void) {
    reqlog = cJSON_CreateArray();
    /* login.json exactly in the shape the Node version saved (alexa-cookie2 registration data) */
    const char *oldlogin = "{\"loginCookie\":\"frc=F; map-md=M; session-id=S\",\"frc\":\"F\",\"map-md\":\"M\",\"deviceId\":\"DEVOLD\",\"verifier\":\"V\","
        "\"deviceSerial\":\"SEROLD\",\"refreshToken\":\"Atnr|old+refresh/token==\",\"tokenDate\":1765999000000,\"macDms\":{\"adp_token\":\"a\"},"
        "\"amazonPage\":\"amazon.com\",\"localCookie\":\"session-id=OLD; ubid-main=U; at-main=Atza|OLD; csrf=111\",\"csrf\":\"111\",\"dataVersion\":2}";
    f_write(NULL, "login.json", oldlogin, strlen(oldlogin));
    f_write(NULL, "settings.json", "{\"amazonPage\":\"amazon.com\",\"language\":\"en-US\",\"method\":\"voice\"}", 63);

    pc_platform p; memset(&p, 0, sizeof p);
    p.http = f_http; p.mono_ms = f_mono; p.wall_ms = f_wall; p.sleep_ms = f_sleep; p.random = f_rand;
    p.read_file = f_read; p.write_file = f_write; p.delete_file = f_del; p.log = f_log; p.local_now = f_local;
    E = pc_engine_new(&p);
    pc_model m;

    printf("1. startup with the existing sign-in\n");
    mark("startup");
    pc_post(E, J_STARTUP); run_all();
    pc_snapshot(E, &m);
    CHECK(m.phase == PH_READY);
    CHECK(count_exchange == 1);                     /* first run of the tray app refreshes once */
    CHECK(m.nplugs == 4);
    if (m.nplugs == 4) {
        CHECK(!strcmp(m.plugs[0].name, "Death Bulb")); CHECK(!strcmp(m.plugs[1].name, "Exhaust"));
        CHECK(!strcmp(m.plugs[2].name, "Fan"));        CHECK(!strcmp(m.plugs[3].name, "Heat Press"));
    }
    CHECK(plug(&m, "Exhaust") && plug(&m, "Exhaust")->on == 1);
    CHECK(plug(&m, "Fan") && plug(&m, "Fan")->on == 0);
    CHECK(plug(&m, "Death Bulb") && plug(&m, "Death Bulb")->reachable == 0);
    CHECK(!strcmp(m.echo_used, "AE Trophy Alexa"));
    CHECK(m.last_state_ok == clock_ms);
    { cJSON *lj = cJSON_Parse(files[file_idx("login.json")][1]);
      const char *lc = cJSON_GetObjectItem(lj, "localCookie")->valuestring;
      printf("   new localCookie: %s\n", lc);
      CHECK(strstr(lc, "csrf=777") && strstr(lc, "session-id=NEWSID"));
      CHECK(cJSON_GetObjectItem(lj, "macDms") && cJSON_GetObjectItem(lj, "refreshToken"));   /* old fields kept */
      CHECK(cJSON_GetObjectItem(lj, "tokenDate")->valuedouble == wall);
      cJSON_Delete(lj); }
    CHECK(strstr(files[file_idx("settings.json")][1], "\"trayChecked\":true") && strstr(files[file_idx("settings.json")][1], "\"method\":\"voice\""));
    { cJSON *r = last_req("/api/behaviors/preview"); CHECK(r == NULL); }
    { cJSON *r = last_req("/api/customer-status");
      CHECK(r && !strcmp(cJSON_GetObjectItem(r, "host")->valuestring, "alexa.amazon.com"));
      CHECK(r && !strcmp(cJSON_GetObjectItem(cJSON_GetObjectItem(r, "headers"), "csrf")->valuestring, "777")); }
    { cJSON *r = last_req("/nexus/v1/graphql"); CHECK(r && !strcmp(cJSON_GetObjectItem(r, "host")->valuestring, "na-api-alexa.amazon.com")); }

    CHECK(AEV->volume == 42 && echo_of(&m, "G090ROBERT")->volume == 10 && count_volread == 1);
    CHECK(m.nvol == 1 && !strcmp(m.echos[m.vol_echo[0]].serial, "G0AETROPHY") && !m.vol_linked);   /* default: the command Echo's slider */     /* AE Trophy Alexa's volume read at start-up */

    printf("2. press On for Fan\n");
    mark("send");
    pc_post_send(E, m.plugs[2].id, 1);
    pc_snapshot(E, &m); CHECK(plug(&m, "Fan")->sending == 1);
    run_all();
    pc_snapshot(E, &m);
    CHECK(count_preview == 1);
    CHECK(plug(&m, "Fan")->on == 1 && plug(&m, "Fan")->sending == 0 && plug(&m, "Fan")->msg[0] == 0);

    printf("3. quick repeated presses are merged and spaced 1.5 s apart\n");
    mark("burst");
    uint64_t t0 = clock_ms;
    pc_post_send(E, m.plugs[2].id, 0);
    pc_post_send(E, m.plugs[2].id, 1);
    pc_post_send(E, m.plugs[2].id, 0);   /* only this one for Fan counts */
    pc_post_send(E, m.plugs[1].id, 0);   /* Exhaust */
    pc_job j; uint64_t w;
    CHECK(pc_next_job(E, &j, &w) == 0 && w > 0 && w <= 1500);
    run_all();
    CHECK(count_preview == 3);
    CHECK(clock_ms - t0 >= 3000 - 1 && clock_ms - t0 <= 3100);   /* two sends, each 1.5 s after the previous one */
    pc_snapshot(E, &m);
    CHECK(plug(&m, "Fan")->on == 0 && plug(&m, "Exhaust")->on == 0);

    printf("4. Amazon refuses twice: retried after 5 s and 5 s more, then it goes through\n");
    mark("rate");
    clock_ms += 5000;
    sc_preview_refuse_n = 2;
    int c0 = count_preview;
    uint64_t before = clock_ms;
    pc_post_send(E, m.plugs[3].id, 1);
    CHECK(pc_next_job(E, &j, &w) == 1); pc_run_job(E, &j);           /* first try: refused */
    pc_snapshot(E, &m);
    CHECK(plug(&m, "Heat Press")->sending == 1 && strstr(plug(&m, "Heat Press")->msg, "Retrying") != NULL);
    CHECK(pc_next_job(E, &j, &w) == 0 && w == 5000);
    pc_post(E, J_STATES);                                              /* not held up by the waiting retry */
    CHECK(pc_next_job(E, &j, &w) == 1 && j.type == J_STATES); pc_run_job(E, &j);
    run_all();
    CHECK(count_preview == c0 + 3 && clock_ms - before == 10000);
    pc_snapshot(E, &m);
    CHECK(plug(&m, "Heat Press")->on == 1 && plug(&m, "Heat Press")->sending == 0 && plug(&m, "Heat Press")->msg[0] == 0);

    printf("4a. Amazon stays busy: gives up after 45 s\n");
    mark("rate2");
    clock_ms += 5000;
    sc_preview_rate = 1;
    c0 = count_preview; before = clock_ms;
    pc_post_send(E, m.plugs[3].id, 0);
    run_all();
    pc_snapshot(E, &m);
    CHECK(count_preview == c0 + 7 && clock_ms - before == 45000);     /* tries at 0, 5, 10, 15, 25, 35, 45 s */
    CHECK(strstr(plug(&m, "Heat Press")->msg, "stayed busy") != NULL);
    CHECK(plug(&m, "Heat Press")->on == 1 && plug(&m, "Heat Press")->sending == 0);
    sc_preview_rate = 0;

    printf("4a2. a new press while retrying replaces the old one\n");
    clock_ms += 5000;
    sc_preview_refuse_n = 1;
    c0 = count_preview;
    pc_post_send(E, m.plugs[3].id, 0);
    CHECK(pc_next_job(E, &j, &w) == 1); pc_run_job(E, &j);           /* refused, waiting to retry */
    pc_post_send(E, m.plugs[3].id, 1);                                 /* changed their mind */
    run_all();
    pc_snapshot(E, &m);
    CHECK(count_preview == c0 + 2 && plug(&m, "Heat Press")->on == 1 && plug(&m, "Heat Press")->sending == 0);
    { cJSON *r = last_req("/api/behaviors/preview"); CHECK(r && strstr(cJSON_GetObjectItem(r, "body")->valuestring, "turn on heat press")); }

    printf("4b. volume slider: only the last value is sent; a plug command goes first\n");
    mark("volume");
    clock_ms += 5000;
    int p0 = count_preview;
    pc_post_volume(E, "G0AETROPHY", 30); pc_post_volume(E, "G0AETROPHY", 48); pc_post_volume(E, "G0AETROPHY", 55);
    pc_post_send(E, m.plugs[2].id, 1);
    pc_snapshot(E, &m); CHECK(AEV->volume == 55 && AEV->vsending == 1);
    CHECK(pc_next_job(E, &j, &w) == 1 && j.type == J_SEND); pc_run_job(E, &j);
    CHECK(pc_next_job(E, &j, &w) == 0 && w > 0 && w <= 1500);
    run_all();
    pc_snapshot(E, &m);
    CHECK(count_preview == p0 + 2 && AEV->volume == 55 && AEV->vsending == 0 && AEV->vmsg[0] == 0);
    { cJSON *r = last_req("/api/behaviors/preview"); FILE *f = fopen("build/volume_body.txt", "w"); fputs(cJSON_GetObjectItem(r, "body")->valuestring, f); fclose(f); }
    pc_post(E, J_READ_VOLUME); run_all();
    pc_snapshot(E, &m); CHECK(AEV->volume == 42);        /* the fake Amazon still says 42 */

    printf("4b2. a refused volume change is retried too\n");
    clock_ms += 5000;
    sc_preview_refuse_n = 1; p0 = count_preview;
    pc_post_volume(E, "G0AETROPHY", 60);
    run_all();
    pc_snapshot(E, &m);
    CHECK(count_preview == p0 + 2 && AEV->volume == 60 && AEV->vsending == 0 && AEV->vmsg[0] == 0);

    printf("4b3. two volume sliders: each Echo gets its own value; an offline one is refused here\n");
    { const char *two[] = { "G0AETROPHY", "G090ROBERT" };
      pc_set_volume_echos(E, two, 2);
      pc_snapshot(E, &m);
      CHECK(m.nvol == 2 && !strcmp(m.echos[m.vol_echo[1]].serial, "G090ROBERT"));
      clock_ms += 5000; p0 = count_preview;
      pc_post_volume(E, "G0AETROPHY", 30); pc_post_volume(E, "G090ROBERT", 70); pc_post_volume(E, "G0AETROPHY", 40);
      run_all();
      pc_snapshot(E, &m);
      CHECK(count_preview == p0 + 1 && AEV->volume == 40 && echo_of(&m, "G090ROBERT")->volume == 70);   /* both in one request */
      { cJSON *q = last_req("/api/behaviors/preview"); FILE *f = fopen("build/volume_multi.txt", "w"); fputs(cJSON_GetObjectItem(q, "body")->valuestring, f); fclose(f); }
      cJSON *r = last_req("/api/behaviors/preview");
      CHECK(r && strstr(cJSON_GetObjectItem(r, "body")->valuestring, "G090ROBERT") && strstr(cJSON_GetObjectItem(r, "body")->valuestring, "70"));
      p0 = count_preview;
      pc_post_volume(E, "G0ALLY", 50); run_all();      /* Ally's Echo is offline */
      pc_snapshot(E, &m);
      CHECK(count_preview == p0 && strstr(echo_of(&m, "G0ALLY")->vmsg, "offline") && !echo_of(&m, "G0ALLY")->vsending);
      pc_set_volume_linked(E, 1);
      run_all();
      CHECK(strstr(files[file_idx("settings.json")][1], "\"volumeEchos\":[\"G0AETROPHY\",\"G090ROBERT\"]") != NULL);
      CHECK(strstr(files[file_idx("settings.json")][1], "\"volumeLinked\":true") != NULL);
      pc_set_volume_echos(E, NULL, 0);                 /* none chosen: back to the command Echo */
      pc_snapshot(E, &m); CHECK(m.nvol == 1 && !strcmp(m.echos[m.vol_echo[0]].serial, "G0AETROPHY") && m.vol_linked);
      pc_set_volume_echos(E, two, 2); pc_set_volume_linked(E, 1); run_all();
      pc_post(E, J_STARTUP); run_all();                /* restart: the choice is read back from settings.json */
      pc_snapshot(E, &m);
      CHECK(m.phase == PH_READY && m.nvol == 2 && m.vol_linked && !strcmp(m.echos[m.vol_echo[1]].serial, "G090ROBERT"));
      CHECK(AEV->volume == 42 && echo_of(&m, "G090ROBERT")->volume == 10);   /* both read again */
      pc_set_volume_linked(E, 0); run_all(); }

    printf("4d. now playing, cover picture and player buttons\n");
    { pc_post(E, J_NOWPLAYING); run_all();
      pc_snapshot(E, &m);
      const pc_echo *ae = AEV, *rb = echo_of(&m, "G090ROBERT");
      CHECK(count_sess == 1 && count_np == 0);                   /* one request covers both Echos */
      CHECK(ae->np_state == 1 && !strcmp(ae->np_title, "Song Title") && !strcmp(ae->np_artist, "The Artist"));
      CHECK(!strcmp(ae->np_source, "Amazon Music") && ae->np_pp && ae->np_next && !ae->np_prev);
      CHECK(rb->np_state == 1 && !strcmp(rb->np_title, "Song Title"));   /* in the same group playback */
      { cJSON *r = last_req("/api/np/list-media-sessions?deviceSerialNumber=G0AETROPHY&deviceType=A4ZXE0RM7LQ7A");
        CHECK(r && !strcmp(cJSON_GetObjectItem(r, "host")->valuestring, "alexa.amazon.com") && !strcmp(cJSON_GetObjectItem(r, "method")->valuestring, "GET")); }
      unsigned char *d; size_t n;
      CHECK(count_art == 1 && pc_get_art(E, "https://m.media-amazon.com/images/I/cover.jpg", &d, &n) && n > 10 && d[0] == 0xFF);
      free(d);
      cJSON *r = NULL, *it2;
      cJSON_ArrayForEach(it2, reqlog) { cJSON *hs = cJSON_GetObjectItem(it2, "host"); if (hs && !strcmp(hs->valuestring, "m.media-amazon.com")) r = it2; }
      CHECK(r && !cJSON_GetObjectItem(cJSON_GetObjectItem(r, "headers"), "Cookie") && !cJSON_GetObjectItem(cJSON_GetObjectItem(r, "headers"), "csrf"));   /* no Amazon sign-in sent to the picture server */
      pc_post(E, J_NOWPLAYING); run_all();
      CHECK(count_sess == 1 && count_art == 1);                  /* too soon: skipped */
      clock_ms += 5000;
      pc_post(E, J_NOWPLAYING); run_all();
      CHECK(count_sess == 1);                                    /* 5 s later: still too soon (every 10 s) */
      clock_ms += 5000;
      sc_sess_403 = 1;                                           /* sessions refused for every Echo: the older request per Echo */
      pc_post(E, J_NOWPLAYING); run_all();
      pc_snapshot(E, &m);
      CHECK(count_sess == 3 && count_np == 2 && count_art == 1 && AEV->np_state == 1);
      sc_sess_403 = 0;
      clock_ms += 5000;
      sc_np_refuse_n = 1;
      pc_post_media(E, "G0AETROPHY", PC_PAUSE);
      pc_snapshot(E, &m); CHECK(AEV->np_sending == 1);
      run_all();
      pc_snapshot(E, &m);
      CHECK(AEV->np_state == 2 && AEV->np_sending == 0 && AEV->vmsg[0] == 0);   /* refused once, retried, went through */
      r = last_req("/api/np/command?deviceSerialNumber=G0AETROPHY&deviceType=A4ZXE0RM7LQ7A");
      CHECK(r && !strcmp(cJSON_GetObjectItem(r, "body")->valuestring, "{\"contentFocusClientId\":null,\"type\":\"PauseCommand\"}"));
      clock_ms += 5000;
      pc_post_media(E, "G0AETROPHY", PC_NEXT); run_all();
      pc_post_media(E, "G0ALLY", PC_PLAY); run_all();             /* offline Echo */
      clock_ms += 10000;
      pc_post(E, J_NOWPLAYING); run_all();                       /* sessions again: learns the playback's group */
      sc_np_only_group = 1;                                      /* only the group takes commands, like Amazon does */
      int nc = count_npcmd;
      pc_post_media(E, "G0AETROPHY", PC_PAUSE); run_all();
      pc_snapshot(E, &m);
      CHECK(count_npcmd == nc + 1);                              /* straight to the group, no refused tries */
      CHECK(AEV->np_state == 2 && AEV->vmsg[0] == 0 && echo_of(&m, "G090ROBERT")->np_state == 2);   /* both show paused */
      r = last_req("/api/np/command?deviceSerialNumber=GROUP1&deviceType=A3C9PE6TNYLTCH");
      CHECK(r && strstr(cJSON_GetObjectItem(r, "body")->valuestring, "PauseCommand"));
      sc_np_only_group = 0; sc_np_none = 1;                      /* nobody takes it: "resume" typed to the Echo */
      clock_ms += 5000;
      int pv = count_preview;
      pc_post_media(E, "G0AETROPHY", PC_PLAY); run_all();
      pc_snapshot(E, &m);
      CHECK(count_preview == pv + 1 && AEV->np_state == 1 && AEV->vmsg[0] == 0);
      r = last_req("/api/behaviors/preview");
      CHECK(r && strstr(cJSON_GetObjectItem(r, "body")->valuestring, "\\\"text\\\":\\\"resume\\\""));
      sc_np_none = 0;
      pc_snapshot(E, &m); CHECK(strstr(echo_of(&m, "G0ALLY")->vmsg, "offline") != NULL); }

    printf("4c. command rate-test helpers\n");
    { pc_probe pr; int p1 = count_preview;
      CHECK(pc_probe_command(E, "death bulb", 1, &pr) == PROBE_OK && pr.http == 200 && count_preview == p1 + 1);
      cJSON *r = last_req("/api/behaviors/preview");
      CHECK(r && strstr(cJSON_GetObjectItem(r, "body")->valuestring, "turn on death bulb"));
      sc_preview_rate = 1;
      CHECK(pc_probe_command(E, "Death Bulb", 0, &pr) == PROBE_THROTTLED && pr.http == 429 && count_preview == p1 + 2);   /* no automatic retry */
      sc_preview_rate = 0;
      CHECK(pc_probe_command(E, "Nope", 1, &pr) == PROBE_BAD && !strcmp(pr.detail, "plug not found"));
      CHECK(pc_read_plug(E, "Death Bulb") == -2 && pc_read_plug(E, "Exhaust") == 1);
      CHECK(pc_probe_command_via(E, "Exhaust", 0, "robert's echo dot", &pr) == PROBE_OK);
      r = last_req("/api/behaviors/preview");
      CHECK(r && strstr(cJSON_GetObjectItem(r, "body")->valuestring, "G090ROBERT"));
      CHECK(pc_probe_command_via(E, "Exhaust", 0, "Ally's Echo", &pr) == PROBE_BAD && !strcmp(pr.detail, "Echo not online")); }


    printf("4e. keypad: a toggle checks the real status first, then switches the other way\n");
    mark("keypad");
    clock_ms += 60000;
    pc_snapshot(E, &m);
    CHECK(strstr(files[file_idx("settings.json")][1], "\"hotkeyPlugs\":[\"Heat Press\",\"Fan\",\"Exhaust\",\"\",\"\",\"\"]") != NULL);   /* defaults written at start-up */
    { char nm[128];
      CHECK(pc_hotkey_plug(E, 0, nm, sizeof nm) && !strcmp(nm, "Heat Press"));
      CHECK(pc_hotkey_plug(E, 1, nm, sizeof nm) && !strcmp(nm, "Fan"));
      CHECK(pc_hotkey_plug(E, 2, nm, sizeof nm) && !strcmp(nm, "Exhaust"));
      CHECK(!pc_hotkey_plug(E, 3, nm, sizeof nm)); }
    { unsigned seq0 = m.toast_seq;
      int s0 = count_states, pv0 = count_preview;
      pc_hotkey_toggle(E, 2);                           /* F18: the fake status says Exhaust is on */
      run_all();
      pc_snapshot(E, &m);
      CHECK(count_states == s0 + 1 && count_preview == pv0 + 1);       /* it looked first, then sent once */
      { cJSON *r = last_req("/api/behaviors/preview"); CHECK(r && strstr(cJSON_GetObjectItem(r, "body")->valuestring, "turn off exhaust")); }
      CHECK(m.toast_seq > seq0 && m.toast_kind == PC_TOAST_OFF && !strcmp(m.toast_text, "Exhaust: turning off"));
      CHECK(plug(&m, "Exhaust")->on == 0 && plug(&m, "Exhaust")->sending == 0);

      pc_hotkey_toggle(E, 1); run_all();                /* F17: Fan is off -> on */
      { cJSON *r = last_req("/api/behaviors/preview"); CHECK(r && strstr(cJSON_GetObjectItem(r, "body")->valuestring, "turn on fan")); }
      pc_snapshot(E, &m); CHECK(!strcmp(m.toast_text, "Fan: turning on") && m.toast_kind == PC_TOAST_ON);
      pc_hotkey_toggle(E, 0); run_all();                /* F16: Heat Press is off -> on */
      { cJSON *r = last_req("/api/behaviors/preview"); CHECK(r && strstr(cJSON_GetObjectItem(r, "body")->valuestring, "turn on heat press")); }
      pc_snapshot(E, &m); CHECK(!strcmp(m.toast_text, "Heat Press: turning on"));

      seq0 = m.toast_seq; s0 = count_states; pv0 = count_preview;
      pc_hotkey_toggle(E, 3); run_all();                /* F19 has no plug: nothing happens */
      pc_snapshot(E, &m);
      CHECK(m.toast_seq == seq0 && count_states == s0 && count_preview == pv0);

      clock_ms += 10000;
      s0 = count_states; pv0 = count_preview;
      pc_hotkey_toggle(E, 1); pc_hotkey_toggle(E, 1); run_all();   /* pressed twice before the first went out: ends up flipped back */
      pc_snapshot(E, &m);
      CHECK(count_states == s0 + 1 && count_preview == pv0 + 1);
      { cJSON *r = last_req("/api/behaviors/preview"); CHECK(r && strstr(cJSON_GetObjectItem(r, "body")->valuestring, "turn off fan")); }
      CHECK(!strcmp(m.toast_text, "Fan: turning off")); }

    printf("4e2. status check fails: a check from the last few seconds is used, an old one is not\n");
    clock_ms += 60000;
    pc_post(E, J_STATES); run_all();                    /* a fresh check just before */
    clock_ms += 2000;
    sc_net_down = 1;
    { int pv0 = count_preview;
      pc_hotkey_toggle(E, 2); run_all();                /* check fails, but the 2 s old one is good enough; sending then fails too */
      pc_snapshot(E, &m);
      CHECK(count_preview == pv0);                      /* (no connection: nothing reached the fake Amazon) */
      CHECK(m.toast_kind == PC_TOAST_PROBLEM && !strcmp(m.toast_text, "Exhaust: didn't go through"));
      clock_ms += 30000;
      pc_hotkey_toggle(E, 0); run_all();                /* now the last good check is old: no guessing */
      pc_snapshot(E, &m);
      CHECK(m.toast_kind == PC_TOAST_PROBLEM && !strcmp(m.toast_text, "Heat Press: couldn't check its status"));
      CHECK(plug(&m, "Heat Press")->sending == 0); }
    sc_net_down = 0;

    printf("4e3. Amazon stays busy: the hotkey's pop-up says it didn't go through\n");
    clock_ms += 10000;
    sc_preview_rate = 1;
    pc_hotkey_toggle(E, 1); run_all();
    sc_preview_rate = 0;
    pc_snapshot(E, &m);
    CHECK(m.toast_kind == PC_TOAST_PROBLEM && !strcmp(m.toast_text, "Fan: didn't go through"));

    printf("4f. knob: quick turns are gathered into one volume change\n");
    mark("knob");
    clock_ms += 60000;                                  /* long enough that the volume has to be read again */
    sc_track_vol = 1; sc_ae_vol = 40; sc_ae_muted = 0;
    { int vr0 = count_volread, pv0 = count_preview;
      pc_knob_turn(E, 1); pump();
      pc_snapshot(E, &m);
      CHECK(m.toast_kind == PC_TOAST_VOLUME && !strcmp(m.toast_text, "AE Trophy Alexa"));
      CHECK(m.toast_from == 40 && m.toast_to == 45);    /* read first, then shown: where it is and where it is going */
      for (int k = 0; k < 3; k++) { clock_ms += 100; pc_knob_turn(E, 1); pump(); }
      pc_snapshot(E, &m);
      CHECK(m.toast_from == 40 && m.toast_to == 60 && count_preview == pv0);   /* nothing sent while it is being turned */
      { pc_job jj; uint64_t ww; CHECK(pc_next_job(E, &jj, &ww) == 0 && ww > 0 && ww <= 450); }
      run_all();
      pc_snapshot(E, &m);
      CHECK(count_volread == vr0 + 1 && count_preview == pv0 + 1 && sc_ae_vol == 60);
      CHECK(AEV->volume == 60 && AEV->vsending == 0 && AEV->vmsg[0] == 0);

      vr0 = count_volread; pv0 = count_preview;         /* turned again soon after: the volume is known, no new read */
      clock_ms += 2000;
      pc_knob_turn(E, -1); pc_knob_turn(E, -1); pump(); run_all();
      CHECK(count_volread == vr0 && count_preview == pv0 + 1 && sc_ae_vol == 50);

      clock_ms += 60000; sc_ae_vol = 98;                /* stops at the ends */
      pc_knob_turn(E, 1); pump(); pc_snapshot(E, &m);
      CHECK(m.toast_from == 98 && m.toast_to == 100);
      run_all(); CHECK(sc_ae_vol == 100);
      clock_ms += 60000; sc_ae_vol = 3;
      pc_knob_turn(E, -1); pump(); run_all(); CHECK(sc_ae_vol == 0);

      clock_ms += 60000; sc_ae_vol = 30; pv0 = count_preview;   /* one click up and one down: nothing to send */
      pc_knob_turn(E, 1); pc_knob_turn(E, -1); pump(); run_all();
      CHECK(count_preview == pv0 && sc_ae_vol == 30);

      clock_ms += 60000; sc_net_down = 1;               /* can't read the volume: say so, send nothing */
      pc_knob_turn(E, 1); pump(); run_all();
      sc_net_down = 0;
      pc_snapshot(E, &m);
      CHECK(m.toast_kind == PC_TOAST_PROBLEM && !strcmp(m.toast_text, "AE Trophy Alexa: couldn't read the volume") && sc_ae_vol == 30);

      clock_ms += 10000; sc_ae_vol = 40; sc_preview_rate = 1;   /* Amazon stays busy: pop-up says so; the volume is read again next time */
      pc_knob_turn(E, 1); pump(); run_all();
      sc_preview_rate = 0;
      pc_snapshot(E, &m);
      CHECK(m.toast_kind == PC_TOAST_PROBLEM && !strcmp(m.toast_text, "AE Trophy Alexa: volume change didn't go through") && sc_ae_vol == 40);
      vr0 = count_volread; clock_ms += 1000;
      pc_knob_turn(E, 1); pump(); run_all();
      CHECK(count_volread == vr0 + 1 && sc_ae_vol == 45); }

    printf("4f2. knob with Link on: the other sliders' Echos get the same volume\n");
    mark("knob linked");
    { const char *two[] = { "G0AETROPHY", "G090ROBERT" };
      pc_set_volume_echos(E, two, 2); pc_set_volume_linked(E, 1); run_all();
      clock_ms += 60000; sc_track_vol = 1; sc_ae_vol = 40;
      int pv0 = count_preview;
      pc_knob_turn(E, 1); pump();
      pc_snapshot(E, &m);
      CHECK(m.toast_kind == PC_TOAST_VOLUME && !strcmp(m.toast_text, "AE Trophy Alexa + Robert's Echo Dot") && m.toast_to == 45);
      run_all();
      pc_snapshot(E, &m);
      CHECK(count_preview == pv0 + 1 && sc_ae_vol == 45 && echo_of(&m, "G090ROBERT")->volume == 45);
      cJSON *r = last_req("/api/behaviors/preview");
      CHECK(r && strstr(cJSON_GetObjectItem(r, "body")->valuestring, "G090ROBERT"));
      { const char *three[] = { "G0AETROPHY", "G0ALLY", "G090ROBERT" };   /* the panel's slider; one Echo is offline */
        clock_ms += 5000; pv0 = count_preview;
        pc_post_volumes(E, three, 3, 60); run_all(); pc_snapshot(E, &m);
        CHECK(count_preview == pv0 + 1 && AEV->volume == 60 && echo_of(&m, "G090ROBERT")->volume == 60 && strstr(echo_of(&m, "G0ALLY")->vmsg, "offline"));
        clock_ms += 5000; pv0 = count_preview; sc_preview_refuse_n = 2;   /* refused twice: retried together */
        pc_post_volumes(E, two, 2, 65); run_all(); pc_snapshot(E, &m);
        CHECK(count_preview == pv0 + 3 && AEV->volume == 65 && echo_of(&m, "G090ROBERT")->volume == 65 && !AEV->vsending && !AEV->vmsg[0] && !echo_of(&m, "G090ROBERT")->vsending);
        clock_ms += 60000; sc_preview_rate = 1;                           /* stays busy: one pop-up for both */
        pc_knob_turn(E, 1); pump(); run_all(); sc_preview_rate = 0; pc_snapshot(E, &m);
        CHECK(m.toast_kind == PC_TOAST_PROBLEM && !strcmp(m.toast_text, "AE Trophy Alexa + 1 linked: volume change didn't go through"));
        clock_ms += 5000; pv0 = count_preview; sc_no_joint = 1;           /* joint request not taken: one by one, and it stays that way */
        pc_post_volumes(E, two, 2, 70); run_all(); pc_snapshot(E, &m);
        CHECK(count_preview == pv0 + 3 && sc_ae_vol == 70 && AEV->volume == 70 && echo_of(&m, "G090ROBERT")->volume == 70 && !AEV->vmsg[0]);
        clock_ms += 5000; pv0 = count_preview;
        pc_post_volumes(E, two, 2, 45); run_all(); pc_snapshot(E, &m);
        CHECK(count_preview == pv0 + 2 && sc_ae_vol == 45 && echo_of(&m, "G090ROBERT")->volume == 45);
        sc_no_joint = 0; }
      pc_set_volume_linked(E, 0); run_all();            /* Link off: only the knob's Echo */
      clock_ms += 2000; pv0 = count_preview;
      pc_knob_turn(E, 1); pump(); pc_snapshot(E, &m);
      CHECK(!strcmp(m.toast_text, "AE Trophy Alexa"));
      run_all(); pc_snapshot(E, &m);
      CHECK(count_preview == pv0 + 1 && sc_ae_vol == 50 && echo_of(&m, "G090ROBERT")->volume == 45);
      pc_set_volume_echos(E, NULL, 0); run_all(); }

    printf("4g. knob press: looks at what is playing, then pauses or plays\n");
    mark("play/pause");
    clock_ms += 60000; sc_track_np = 1; sc_np_state = "PLAYING";
    { int ss0 = count_sess, nc0 = count_npcmd;
      pc_knob_press(E); pump(); run_all();
      pc_snapshot(E, &m);
      CHECK(count_sess == ss0 + 1 && count_npcmd == nc0 + 1 && !strcmp(sc_np_state, "PAUSED"));   /* read fresh, then one pause */
      CHECK(m.toast_kind == PC_TOAST_INFO && !strcmp(m.toast_text, "AE Trophy Alexa: pausing"));
      { cJSON *r = last_req("/api/np/command?deviceSerialNumber=GROUP1&deviceType=A3C9PE6TNYLTCH");
        CHECK(r && strstr(cJSON_GetObjectItem(r, "body")->valuestring, "PauseCommand")); }       /* to the group the music plays on */
      clock_ms += 3000;
      pc_knob_press(E); pump(); run_all();                 /* paused now: plays */
      pc_snapshot(E, &m);
      CHECK(!strcmp(sc_np_state, "PLAYING") && !strcmp(m.toast_text, "AE Trophy Alexa: resuming"));
      clock_ms += 3000; nc0 = count_npcmd; ss0 = count_sess;
      pc_knob_press(E); pc_knob_press(E); pump(); run_all();   /* two presses before it was looked at: nothing */
      CHECK(count_npcmd == nc0 && count_sess == ss0 && !strcmp(sc_np_state, "PLAYING"));
      clock_ms += 3000;
      sc_np_state = "PAUSED";                              /* paused from the Alexa app: the press still plays */
      pc_knob_press(E); pump(); run_all();
      CHECK(!strcmp(sc_np_state, "PLAYING"));
      clock_ms += 3000;
      sc_np_none = 1; sc_preview_rate = 1;                 /* nothing takes it and Amazon stays busy: a pop-up says so */
      pc_knob_press(E); pump(); run_all();
      pc_snapshot(E, &m);
      CHECK(m.toast_kind == PC_TOAST_PROBLEM && !strcmp(m.toast_text, "AE Trophy Alexa: pause didn't go through"));
      CHECK(!pc_busy(E));
      sc_np_none = 0; sc_preview_rate = 0;
      clock_ms += 3000;
      sc_sess_403 = 1;                                     /* sessions refused: the older request still tells it */
      pc_knob_press(E); pump(); run_all();
      pc_snapshot(E, &m);
      CHECK(!strcmp(sc_np_state, "PAUSED") && !strcmp(m.toast_text, "AE Trophy Alexa: pausing"));
      sc_sess_403 = 0;
      clock_ms += 60000; sc_net_down = 1;                  /* no internet and nothing recent: says it couldn't check */
      pc_knob_press(E); pump(); run_all();
      pc_snapshot(E, &m);
      CHECK(m.toast_kind == PC_TOAST_PROBLEM && !strcmp(m.toast_text, "AE Trophy Alexa: couldn't check what's playing"));
      sc_net_down = 0; }
    sc_track_np = 0; sc_np_state = "PLAYING";
    sc_track_vol = 0;


    printf("4h. settings: own names, hidden plugs, command spacing, keys\n");
    mark("settings");
    clock_ms += 60000;
    { static pc_settings st;
      pc_get_settings(E, &st);
      CHECK(st.nplugs == 4 && st.poll_s == 5 && st.gap_ms == 1500 && st.toast_on == 1 && st.toast_len == 1 && st.show_np == 1);
      CHECK(st.hk_key[0] == 0x7F && st.hk_key[3] == 0x82 && st.hk_key[4] == 0 && st.hk_key[6] == 0x85 && st.hk_key[8] == 0x87);
      CHECK(st.knob_step == 5 && st.auto_update == 1 && !strcmp(st.hk_plug[2], "Exhaust") && st.hk_plug[3][0] == 0);
      int ix = -1, ib = -1, ia = -1;
      for (int i = 0; i < st.nplugs; i++) { if (!strcmp(st.plugs[i].name, "Exhaust")) ix = i; if (!strcmp(st.plugs[i].name, "Death Bulb")) ib = i; }
      for (int i = 0; i < st.nechos; i++) if (!strcmp(st.echos[i].serial, "G0AETROPHY")) ia = i;
      CHECK(ix >= 0 && ib >= 0 && ia >= 0 && st.echos[ia].slider == 1);
      strcpy(st.plugs[ix].label, "Laser exhaust"); st.plugs[ix].dot = 1;
      st.plugs[ib].hidden = 1;
      strcpy(st.echos[ia].label, "Shop speaker");
      st.gap_ms = 3000; st.knob_step = 10;
      strcpy(st.hk_plug[3], "laser exhaust");                 /* a key can name the plug by its own name too */
      st.hk_key[4] = 0x41 | (0x2 << 8);                         /* Ctrl+A */
      pc_apply_settings(E, &st); run_all();
      const char *sf = files[file_idx("settings.json")][1];
      CHECK(strstr(sf, "\"label\":\"Laser exhaust\"") && strstr(sf, "\"dot\":true") && strstr(sf, "\"hidden\":true"));
      CHECK(strstr(sf, "\"commandGapMs\":3000") && strstr(sf, "\"echoLabels\":{\"G0AETROPHY\":\"Shop speaker\"}") && strstr(sf, "\"knobStep\":10"));
      CHECK(strstr(sf, "\"hotkeyKeys\":[127,128,129,130,577,0,133,134,135]") != NULL);
      pc_snapshot(E, &m);
      CHECK(!strcmp(plug(&m, "Exhaust")->label, "Laser exhaust") && plug(&m, "Exhaust")->dot == 1 && plug(&m, "Death Bulb")->hidden == 1);
      CHECK(!strcmp(plug(&m, "Fan")->label, "Fan") && plug(&m, "Fan")->hidden == 0 && !strcmp(AEV->label, "Shop speaker"));

      pc_hotkey_toggle(E, 3); run_all(); pc_snapshot(E, &m);   /* F19 now set: found by its own name; Alexa still gets the real name */
      CHECK(strstr(m.toast_text, "Laser exhaust: turning ") == m.toast_text);
      { cJSON *r = last_req("/api/behaviors/preview"); CHECK(r && strstr(cJSON_GetObjectItem(r, "body")->valuestring, " exhaust\\\"")); }

      clock_ms += 10000;                                        /* commands now wait 3 s for each other */
      uint64_t g0 = clock_ms;
      pc_post_send(E, plug(&m, "Fan")->id, 1); pc_post_send(E, plug(&m, "Heat Press")->id, 1); pc_post_send(E, plug(&m, "Exhaust")->id, 0);
      run_all();
      CHECK(clock_ms - g0 == 6000);

      clock_ms += 60000; sc_track_vol = 1; sc_ae_vol = 30;     /* knob: own name, 10 per click */
      pc_knob_turn(E, 1); pump(); pc_snapshot(E, &m);
      CHECK(!strcmp(m.toast_text, "Shop speaker") && m.toast_to == 40);
      run_all(); CHECK(sc_ae_vol == 40); sc_track_vol = 0;

      pc_engine *E6 = pc_engine_new(&p); pc_engine *keep6 = E; E = E6;   /* kept after a restart */
      pc_post(E, J_STARTUP); run_all(); pc_snapshot(E, &m);
      CHECK(!strcmp(plug(&m, "Exhaust")->label, "Laser exhaust") && plug(&m, "Death Bulb")->hidden && !strcmp(AEV->label, "Shop speaker"));
      { static pc_settings s2; pc_get_settings(E, &s2); CHECK(s2.gap_ms == 3000 && s2.knob_step == 10 && s2.hk_key[4] == 577 && !strcmp(s2.hk_plug[3], "laser exhaust")); }
      E = keep6; pc_engine_free(E6);

      pc_get_settings(E, &st);                                  /* back to how it was, for the tests after this */
      for (int i = 0; i < st.nplugs; i++) { st.plugs[i].label[0] = 0; st.plugs[i].hidden = 0; st.plugs[i].dot = 0; }
      for (int i = 0; i < st.nechos; i++) st.echos[i].label[0] = 0;
      st.gap_ms = 1500; st.knob_step = 5; st.hk_plug[3][0] = 0; st.hk_key[4] = 0;
      pc_apply_settings(E, &st); run_all();
      CHECK(strstr(files[file_idx("settings.json")][1], "\"plugs\":{}") && strstr(files[file_idx("settings.json")][1], "\"echoLabels\":{}")); }

    printf("4i. automatic turn-off: after a time on, and at a time of day\n");
    mark("autooff");
    clock_ms += 60000;
    sc_track_plugs = 1; mock_on[0] = 0; mock_on[1] = 0; mock_on[2] = 0;
    t_day = 20261221; t_min = 9 * 60;
    pc_post(E, J_STATES); run_all();
    { static pc_settings st;
      pc_get_settings(E, &st);
      for (int i = 0; i < st.nplugs; i++) {
          if (!strcmp(st.plugs[i].name, "Heat Press")) st.plugs[i].auto_min = 120;
          if (!strcmp(st.plugs[i].name, "Fan")) st.plugs[i].off_at = 18 * 60;
      }
      pc_apply_settings(E, &st); run_all();
      CHECK(strstr(files[file_idx("settings.json")][1], "\"autoOffMin\":120") && strstr(files[file_idx("settings.json")][1], "\"offAt\":1080")); }
    pc_snapshot(E, &m);
    pc_post_send(E, plug(&m, "Heat Press")->id, 1); run_all();
    CHECK(mock_on[2] == 1);
    #define CHECKSTATES() do { clock_ms += 5000; pc_post(E, J_STATES); run_all(); pc_snapshot(E, &m); } while (0)
    { int pv0 = count_preview;
      clock_ms += 60 * 60000; CHECKSTATES();                  /* 1 h: nothing yet */
      CHECK(count_preview == pv0 && mock_on[2] == 1);
      clock_ms += 60 * 60000; CHECKSTATES();                  /* past 2 h: off */
      CHECK(count_preview == pv0 + 1 && mock_on[2] == 0);
      CHECK(m.toast_kind == PC_TOAST_OFF && !strcmp(m.toast_text, "Heat Press: on for 2 h, turning off"));
      CHECKSTATES(); CHECK(count_preview == pv0 + 1); }

    mock_on[2] = 1;                                           /* turned on by voice: the clock starts when it is seen */
    CHECKSTATES();
    { int pv0 = count_preview;
      clock_ms += 119 * 60000; CHECKSTATES(); CHECK(mock_on[2] == 1 && count_preview == pv0);
      clock_ms += 2 * 60000; CHECKSTATES(); CHECK(mock_on[2] == 0 && count_preview == pv0 + 1); }

    mock_on[1] = 1; t_min = 17 * 60 + 59; CHECKSTATES();     /* Fan at 6:00 PM */
    CHECK(mock_on[1] == 1);
    t_min = 18 * 60 + 1; CHECKSTATES();
    CHECK(mock_on[1] == 0 && !strcmp(m.toast_text, "Fan: it's 6:00 PM, turning off"));
    mock_on[1] = 1; t_min = 18 * 60 + 30; CHECKSTATES();     /* switched on again after 6: left alone */
    t_min = 19 * 60; CHECKSTATES();
    t_day = 20261222; t_min = 10; CHECKSTATES();              /* past midnight: still left alone */
    CHECK(mock_on[1] == 1);
    t_min = 17 * 60; CHECKSTATES();
    t_day = 20261223; t_min = 9 * 60; CHECKSTATES();          /* PC asleep through 6 PM: off when it wakes */
    CHECK(mock_on[1] == 0 && !strcmp(m.toast_text, "Fan: it's 6:00 PM, turning off"));

    printf("4i2. automatic turn-off: Amazon stays busy -> tried again after 2 minutes; two at once\n");
    mock_on[1] = 1; t_min = 17 * 60 + 58; CHECKSTATES();
    sc_preview_rate = 1;
    t_min = 18 * 60; CHECKSTATES();
    pc_snapshot(E, &m);
    CHECK(mock_on[1] == 1 && m.toast_kind == PC_TOAST_PROBLEM && !strcmp(m.toast_text, "Fan: didn't go through"));
    sc_preview_rate = 0;
    { int pv0 = count_preview;
      CHECKSTATES(); CHECK(count_preview == pv0 && mock_on[1] == 1);   /* not straight away */
      clock_ms += 120000; t_min = 18 * 60 + 3; CHECKSTATES();          /* the time has passed, but the plug was due: tried again */
      CHECK(mock_on[1] == 0); }
    { static pc_settings st;
      pc_get_settings(E, &st);
      for (int i = 0; i < st.nplugs; i++) {
          if (!strcmp(st.plugs[i].name, "Heat Press")) { st.plugs[i].auto_min = 0; st.plugs[i].off_at = 17 * 60 + 30; }
          if (!strcmp(st.plugs[i].name, "Fan")) st.plugs[i].off_at = 17 * 60 + 30;
      }
      pc_apply_settings(E, &st); run_all(); }
    t_day = 20261224; t_min = 17 * 60; mock_on[1] = 1; mock_on[2] = 1; CHECKSTATES();
    t_min = 17 * 60 + 31; CHECKSTATES();
    CHECK(mock_on[1] == 0 && mock_on[2] == 0 && !strcmp(m.toast_text, "Turning off: Fan, Heat Press"));
    { static pc_settings st;                                   /* rules off again */
      pc_get_settings(E, &st);
      for (int i = 0; i < st.nplugs; i++) { st.plugs[i].auto_min = 0; st.plugs[i].off_at = -1; }
      pc_apply_settings(E, &st); run_all(); }
    #undef CHECKSTATES
    sc_track_plugs = 0; mock_on[0] = 1; mock_on[1] = 0; mock_on[2] = 0;
    pc_post(E, J_STATES); clock_ms += 5000; run_all();

    printf("5. status checks are spaced; an expired sign-in is renewed automatically\n");
    mark("states");
    pc_post(E, J_STATES); run_all();    /* a normal check */
    int s0 = count_states;
    pc_post(E, J_STATES); run_all();
    CHECK(count_states == s0);          /* too soon after the last check: skipped */
    clock_ms += 15000;
    sc_states_401_once = 1;
    int ex0 = count_exchange;
    pc_post(E, J_STATES); run_all();
    CHECK(count_exchange == ex0 + 1 && count_states == s0 + 2);
    pc_snapshot(E, &m); CHECK(m.phase == PH_READY && m.last_state_ok == clock_ms);

    printf("6. Amazon rejects the saved sign-in -> signed out\n");
    mark("reject");
    clock_ms += 15000;
    sc_states_401_once = 1; sc_exchange_400 = 1;
    pc_post(E, J_STATES); run_all();
    pc_snapshot(E, &m);
    CHECK(m.phase == PH_SIGNED_OUT);
    sc_exchange_400 = 0;

    printf("7. fresh sign-in\n");
    mark("login");
    char url[4096];
    CHECK(pc_login_url(E, url, sizeof url));
    printf("   url: %.140s...\n", url);
    { FILE *f = fopen("build/login_url.txt", "w"); fputs(url, f); fclose(f); }
    pc_post_login(E, "https://www.amazon.com/ap/signin?no=code");
    run_all();
    pc_snapshot(E, &m); CHECK(m.login_error[0] && m.phase == PH_SIGNED_OUT && count_register == 0);
    CHECK(pc_looks_like_login_url("https://www.amazon.com/ap/maplanding?openid.assoc_handle=amzn_dp_project_dee_ios&openid.oa2.authorization_code=ANabcDEF123&openid.return_to=x"));
    pc_post_login(E, "https://www.amazon.com/ap/maplanding?openid.assoc_handle=amzn_dp_project_dee_ios&openid.oa2.authorization_code=ANabcDEF123&openid.return_to=x");
    run_all();
    pc_snapshot(E, &m);
    CHECK(count_register == 1 && m.login_done == 1 && m.phase == PH_READY && m.nplugs == 4);
    { cJSON *lj = cJSON_Parse(files[file_idx("login.json")][1]);
      CHECK(!strcmp(cJSON_GetObjectItem(lj, "refreshToken")->valuestring, "Atnr|NEWREFRESH"));
      CHECK(!strcmp(cJSON_GetObjectItem(lj, "deviceAppName")->valuestring, "Plug Control"));
      CHECK(cJSON_GetObjectItem(lj, "macDms") && cJSON_GetObjectItem(lj, "deviceId") && cJSON_GetObjectItem(lj, "deviceSerial"));
      printf("   loginCookie: %s\n", cJSON_GetObjectItem(lj, "loginCookie")->valuestring);
      cJSON_Delete(lj); }
    { cJSON *r = last_req("/ap/exchangetoken/cookies");
      CHECK(strstr(cJSON_GetObjectItem(r, "body")->valuestring, "app_name=Plug%20Control")); }

    printf("8. no internet at start-up\n");
    mark("offline");
    sc_net_down = 1;
    pc_engine *E2 = pc_engine_new(&p);
    pc_engine *keep = E; E = E2;
    pc_post(E, J_STARTUP); run_all();
    pc_snapshot(E, &m);
    CHECK(m.phase == PH_OFFLINE);
    CHECK(file_idx("login.json") >= 0);   /* the sign-in is kept */
    sc_net_down = 0;
    pc_post(E, J_STARTUP); run_all();
    pc_snapshot(E, &m); CHECK(m.phase == PH_READY);
    E = keep;

    printf("9. choosing an Echo is saved\n");
    pc_set_echo(E, "G090ROBERT");
    pc_snapshot(E, &m); CHECK(!strcmp(m.echo_used, "Robert's Echo Dot") && !strcmp(m.echo_used_serial, "G090ROBERT"));
    run_all();
    CHECK(strstr(files[file_idx("settings.json")][1], "\"echo\":\"G090ROBERT\"") != NULL);
    pc_set_echo(E, "G0ALLY");              /* offline: falls back to the first Echo online */
    pc_snapshot(E, &m); CHECK(!strcmp(m.echo_used, "Robert's Echo Dot"));
    pc_set_echo(E, "");
    run_all();
    pc_snapshot(E, &m); CHECK(!strcmp(m.echo_used, "AE Trophy Alexa"));
    CHECK(strstr(files[file_idx("settings.json")][1], "\"echo\":\"\"") != NULL);
    pc_set_echo(E, "G090ROBERT"); pc_set_echo(E, "G0AETROPHY");   /* two quick choices: one save, the last one */
    run_all();
    CHECK(strstr(files[file_idx("settings.json")][1], "\"echo\":\"G0AETROPHY\"") != NULL);

    printf("9b. drag to reorder: applied now, saved, kept after reloading the list\n");
    pc_snapshot(E, &m);
    int ex_on = plug(&m, "Exhaust")->on, hp_on = plug(&m, "Heat Press")->on, db_r = plug(&m, "Death Bulb")->reachable;
    { const char *ids[4] = { m.plugs[1].id, m.plugs[3].id, m.plugs[0].id, m.plugs[2].id };   /* Exhaust, Heat Press, Death Bulb, Fan */
      pc_set_order(E, ids, 4); }
    pc_snapshot(E, &m);
    CHECK(!strcmp(m.plugs[0].name, "Exhaust") && !strcmp(m.plugs[1].name, "Heat Press") && !strcmp(m.plugs[2].name, "Death Bulb") && !strcmp(m.plugs[3].name, "Fan"));
    CHECK(plug(&m, "Exhaust")->on == ex_on && plug(&m, "Heat Press")->on == hp_on && plug(&m, "Death Bulb")->reachable == db_r);   /* states move with their plugs */
    CHECK(ex_on == 1 && db_r == 0);
    run_all();
    CHECK(strstr(files[file_idx("settings.json")][1], "\"order\":[\"1e70-exhaust\",\"b9f8-press\",\"c26a-bulb\",\"6a1b-fan\"]") != NULL);
    pc_post(E, J_RELOAD); run_all();
    pc_snapshot(E, &m);
    CHECK(m.nplugs == 4 && !strcmp(m.plugs[0].name, "Exhaust") && !strcmp(m.plugs[1].name, "Heat Press") && !strcmp(m.plugs[2].name, "Death Bulb") && !strcmp(m.plugs[3].name, "Fan"));
    { pc_engine *E3 = pc_engine_new(&p); pc_engine *keep2 = E; E = E3;            /* a fresh start reads the saved order */
      pc_post(E, J_STARTUP); run_all(); pc_snapshot(E, &m);
      CHECK(m.phase == PH_READY && !strcmp(m.plugs[0].name, "Exhaust") && !strcmp(m.plugs[3].name, "Fan"));
      E = keep2; pc_engine_free(E3); }


    printf("9c. keypad settings: plug names, knob Echo and step come from settings.json\n");
    { const char *sj = "{\"amazonPage\":\"amazon.com\",\"language\":\"en-US\",\"trayChecked\":true,\"hotkeyPlugs\":[\"death\",\"nothing here\",\"EXHAUST\",\"\"],"
                       "\"knobEcho\":\"ae trophy alexa\",\"knobStep\":2,\"mutePrev\":35,\"autoUpdate\":false}";
      f_write(NULL, "settings.json", sj, strlen(sj));
      pc_engine *E4 = pc_engine_new(&p); pc_engine *keep4 = E; E = E4;
      sc_track_vol = 1;
      pc_post(E, J_STARTUP); run_all(); pc_snapshot(E, &m);
      CHECK(m.phase == PH_READY);
      pc_hotkey_toggle(E, 0); run_all(); pc_snapshot(E, &m);              /* "death" finds Death Bulb, which Alexa says is not responding */
      CHECK(m.toast_kind == PC_TOAST_PROBLEM && !strcmp(m.toast_text, "Death Bulb: not responding"));
      pc_hotkey_toggle(E, 1); run_all(); pc_snapshot(E, &m);
      CHECK(m.toast_kind == PC_TOAST_PROBLEM && !strcmp(m.toast_text, "No plug named \"nothing here\""));
      { int pv0 = count_preview;
        pc_hotkey_toggle(E, 2); run_all(); pc_snapshot(E, &m);            /* any capitals */
        CHECK(count_preview == pv0 + 1 && !strcmp(m.toast_text, "Exhaust: turning off")); }
      clock_ms += 60000; sc_ae_vol = 35;
      { static pc_settings st9; pc_get_settings(E, &st9); CHECK(st9.auto_update == 0); }
      pc_knob_turn(E, 1); pump(); run_all();                               /* two points per click */
      CHECK(sc_ae_vol == 37);
      sc_track_vol = 0;
      E = keep4; pc_engine_free(E4);
      const char *sj2 = "{\"amazonPage\":\"amazon.com\",\"language\":\"en-US\",\"trayChecked\":true,\"knobEcho\":\"Ally's Echo\"}";
      f_write(NULL, "settings.json", sj2, strlen(sj2));                    /* an Echo that is offline */
      pc_engine *E5 = pc_engine_new(&p); keep4 = E; E = E5;
      pc_post(E, J_STARTUP); run_all();
      { int vr0 = count_volread;
        pc_knob_turn(E, 1); pump(); run_all(); pc_snapshot(E, &m);
        CHECK(m.toast_kind == PC_TOAST_PROBLEM && !strcmp(m.toast_text, "Ally's Echo is offline") && count_volread == vr0); }
      E = keep4; pc_engine_free(E5); }

    printf("9d. updates: version compare and update/latest.json\n");
    { CHECK(pc_ver_cmp("1.9.0", "1.8.0") > 0 && pc_ver_cmp("1.10.0", "1.9.2") > 0 && pc_ver_cmp("1.9.0", "1.9.0") == 0 && pc_ver_cmp("1.9", "1.9.0") == 0);
      CHECK(pc_ver_cmp("2.0.0", "1.99.99") > 0 && pc_ver_cmp("junk", "0.0.1") < 0);
      char v[32], f[256], h[80]; long n = 0;
      const char *good = "{\"version\":\"1.9.1\",\"file\":\"update/PlugControlSetup.exe\",\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"size\":300000}";
      CHECK(pc_parse_update(good, v, sizeof v, f, sizeof f, h, sizeof h, &n) && !strcmp(v, "1.9.1") && !strcmp(f, "update/PlugControlSetup.exe") && n == 300000);
      CHECK(!pc_parse_update("{\"version\":\"1.9.1\",\"file\":\"../x.exe\",\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"size\":300000}", v, sizeof v, f, sizeof f, h, sizeof h, &n));
      CHECK(!pc_parse_update("{\"version\":\"1.9.1\",\"file\":\"a?b=c\",\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"size\":300000}", v, sizeof v, f, sizeof f, h, sizeof h, &n));
      CHECK(!pc_parse_update("{\"version\":\"1.9.1\",\"file\":\"x.exe\",\"sha256\":\"0123\",\"size\":300000}", v, sizeof v, f, sizeof f, h, sizeof h, &n));
      CHECK(!pc_parse_update("{\"version\":\"v1.9\",\"file\":\"x.exe\",\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"size\":300000}", v, sizeof v, f, sizeof f, h, sizeof h, &n));
      CHECK(!pc_parse_update("not json", v, sizeof v, f, sizeof f, h, sizeof h, &n)); }

    printf("10. sign out\n");
    pc_post(E, J_SIGNOUT); run_all();
    pc_snapshot(E, &m); CHECK(m.phase == PH_SIGNED_OUT && file_idx("login.json") < 0);

    char *s = cJSON_Print(reqlog);
    FILE *f = fopen("build/requests.json", "w"); fputs(s, f); fclose(f);
    cJSON_free(s);
    cJSON_Delete(reqlog);
    pc_engine_free(E); pc_engine_free(E2);
    printf(fails ? "\n%d CHECK(S) FAILED\n" : "\nall engine checks passed\n", fails);
    return fails != 0;
}
