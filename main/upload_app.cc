// Book upload over Wi-Fi: a small web page served by the device. Plain .txt
// files are sent as-is; .epub and .fb2 files are converted to text in the
// browser before upload, so the device only ever stores UTF-8 text.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>

#include "apps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "library.h"
#include "ui.h"
#include "wifi_manager.h"

namespace {

constexpr char kTag[] = "upload";
std::atomic<int> g_uploads{0};
std::string g_last_upload;  // guarded by g_uploads ordering; display only

const char kIndexHtml[] = R"HTML(<!doctype html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>NOTE4 Reader</title>
<style>
body{font-family:system-ui,sans-serif;max-width:640px;margin:0 auto;padding:16px;background:#fafaf7;color:#222}
h1{font-size:1.4em}.box{border:2px dashed #999;border-radius:8px;padding:24px;text-align:center;background:#fff}
li{display:flex;justify-content:space-between;padding:6px 0;border-bottom:1px solid #ddd}
button{cursor:pointer}#log{white-space:pre-wrap;font-size:.9em;color:#555}
</style></head><body>
<h1>NOTE4 Reader &mdash; books</h1>
<div class="box"><p>Choose <b>.txt</b>, <b>.epub</b> or <b>.fb2</b> files</p>
<input type="file" id="f" multiple accept=".txt,.epub,.fb2"></div>
<p id="log"></p>
<h2>On device <small id="usage"></small></h2><ul id="list"></ul>
<script src="https://cdnjs.cloudflare.com/ajax/libs/jszip/3.10.1/jszip.min.js"></script>
<script>
const log=m=>document.getElementById('log').textContent+=m+'\n';
const BLOCK=/^(P|DIV|H[1-6]|LI|BR|TR|BLOCKQUOTE|SECTION|TITLE|SUBTITLE|V|STANZA|EMPTY-LINE)$/i;
function textOf(node){let out='';
 const walk=n=>{if(n.nodeType===3){out+=n.nodeValue.replace(/\s+/g,' ');return}
  if(n.nodeType!==1)return;const t=n.tagName.replace(/^.*:/,'');
  if(/^(SCRIPT|STYLE|HEAD|BINARY)$/i.test(t))return;
  const b=BLOCK.test(t);if(b)out+='\n\n';for(const c of n.childNodes)walk(c);if(b)out+='\n\n'};
 walk(node);return out}
function tidy(s){return s.split(/\n\s*\n/).map(p=>p.trim()).filter(p=>p).join('\n\n')+'\n'}
async function epubToText(file){
 if(!window.JSZip)throw new Error('EPUB needs internet access in this browser (JSZip)');
 const zip=await JSZip.loadAsync(file);
 const container=await zip.file('META-INF/container.xml').async('string');
 const opfPath=container.match(/full-path="([^"]+)"/)[1];
 const base=opfPath.includes('/')?opfPath.replace(/[^/]+$/,''):'';
 const opf=new DOMParser().parseFromString(await zip.file(opfPath).async('string'),'application/xml');
 const items={};for(const i of opf.getElementsByTagName('item'))items[i.getAttribute('id')]=i.getAttribute('href');
 let text='';
 for(const r of opf.getElementsByTagName('itemref')){
  const href=decodeURIComponent(items[r.getAttribute('idref')]||'');const f=zip.file(base+href);if(!f)continue;
  const doc=new DOMParser().parseFromString(await f.async('string'),'application/xhtml+xml');
  const body=doc.getElementsByTagName('body')[0]||doc.documentElement;text+=textOf(body)+'\n\n'}
 return tidy(text)}
async function fb2ToText(file){
 const doc=new DOMParser().parseFromString(await file.text(),'application/xml');
 let text='';for(const b of doc.getElementsByTagName('body'))text+=textOf(b);return tidy(text)}
async function upload(file){
 let name=file.name,body=file;
 if(/\.epub$/i.test(name)){log('Converting '+name+' ...');body=await epubToText(file);name=name.replace(/\.epub$/i,'.txt')}
 else if(/\.fb2$/i.test(name)){log('Converting '+name+' ...');body=await fb2ToText(file);name=name.replace(/\.fb2$/i,'.txt')}
 log('Uploading '+name+' ...');
 const r=await fetch('/upload?name='+encodeURIComponent(name),{method:'POST',body});
 log(r.ok?'Saved '+name:'Failed: '+await r.text())}
document.getElementById('f').onchange=async e=>{for(const f of e.target.files){try{await upload(f)}catch(x){log('Error: '+x.message)}}e.target.value='';load()};
async function del(n){if(!confirm('Delete '+n+'?'))return;await fetch('/delete?name='+encodeURIComponent(n),{method:'POST'});load()}
async function load(){const d=await (await fetch('/books')).json();
 document.getElementById('usage').textContent='('+Math.round(d.used/1024)+' / '+Math.round(d.total/1024)+' KB used)';
 const ul=document.getElementById('list');ul.innerHTML='';
 for(const b of d.books){const li=document.createElement('li');const s=document.createElement('span');
  s.textContent=b.name+' ('+Math.ceil(b.size/1024)+' KB)';const x=document.createElement('button');x.textContent='Delete';
  x.onclick=()=>del(b.name);li.append(s,x);ul.append(li)}}
load();
</script></body></html>)HTML";

// Keeps a safe SPIFFS file name: letters, digits, dot, dash, underscore and
// any UTF-8 letters (so Ukrainian titles survive), at most 44 bytes.
std::string SanitizeName(const char* raw) {
    std::string name;
    for (const char* p = raw; *p != '\0';) {
        const unsigned char c = static_cast<unsigned char>(*p);
        if (c >= 0x80) {
            const size_t length = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
            if (length == 1 || std::strlen(p) < length || name.size() + length > 44) {
                break;  // stray byte or name full; never split a sequence
            }
            name.append(p, length);
            p += length;
            continue;
        }
        if (name.size() >= 44) {
            break;
        }
        if (std::isalnum(c) || c == '.' || c == '-' || c == '_') {
            name.push_back(static_cast<char>(c));
        } else if (c == ' ' || c == '+') {
            name.push_back('_');
        }
        ++p;
    }
    while (!name.empty() && name.front() == '.') {
        name.erase(0, 1);
    }
    // Non-ASCII titles sanitize away entirely; pick a numbered name.
    if (name.empty() || strcasecmp(name.c_str(), "txt") == 0) {
        name = "book_" + std::to_string(library::List().size() + 1);
    }
    if (name.size() < 4 || strcasecmp(name.c_str() + name.size() - 4, ".txt") != 0) {
        name += ".txt";
    }
    return name;
}

bool QueryName(httpd_req_t* req, std::string* name) {
    char query[1024];
    char value[768];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "name", value, sizeof(value)) != ESP_OK) {
        return false;
    }
    // Decode %XX escapes in place.
    std::string decoded;
    for (size_t i = 0; value[i] != '\0'; ++i) {
        if (value[i] == '%' && std::isxdigit(static_cast<unsigned char>(value[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(value[i + 2]))) {
            const char hex[3] = {value[i + 1], value[i + 2], 0};
            decoded.push_back(static_cast<char>(std::strtol(hex, nullptr, 16)));
            i += 2;
        } else {
            decoded.push_back(value[i]);
        }
    }
    *name = SanitizeName(decoded.c_str());
    return true;
}

esp_err_t HandleIndex(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, kIndexHtml, HTTPD_RESP_USE_STRLEN);
}

esp_err_t HandleBooks(httpd_req_t* req) {
    size_t used = 0;
    size_t total = 0;
    library::Usage(&used, &total);
    std::string json = "{\"used\":" + std::to_string(used) + ",\"total\":" +
                       std::to_string(total) + ",\"books\":[";
    bool first = true;
    for (const library::Book& book : library::List()) {
        json += first ? "" : ",";
        json += "{\"name\":\"" + book.name + "\",\"size\":" + std::to_string(book.size) + "}";
        first = false;
    }
    json += "]}";
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, json.c_str(), json.size());
}

esp_err_t HandleUpload(httpd_req_t* req) {
    std::string name;
    if (!QueryName(req, &name)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing name");
        return ESP_FAIL;
    }
    size_t used = 0;
    size_t total = 0;
    library::Usage(&used, &total);
    if (req->content_len + used > total) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "not enough space");
        return ESP_FAIL;
    }
    const std::string path = library::PathFor(name);
    const std::string temp = library::PathFor("upload.tmp");
    FILE* file = std::fopen(temp.c_str(), "wb");
    if (file == nullptr) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "cannot create file");
        return ESP_FAIL;
    }
    static char buffer[4096];
    size_t remaining = req->content_len;
    bool ok = true;
    while (remaining > 0) {
        const int got = httpd_req_recv(req, buffer, std::min(remaining, sizeof(buffer)));
        if (got == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (got <= 0 || std::fwrite(buffer, 1, got, file) != static_cast<size_t>(got)) {
            ok = false;
            break;
        }
        remaining -= got;
    }
    std::fclose(file);
    if (!ok) {
        std::remove(temp.c_str());
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "write failed");
        return ESP_FAIL;
    }
    library::Remove(name);  // replace an existing book (and its position)
    std::rename(temp.c_str(), path.c_str());
    ESP_LOGI(kTag, "stored %s (%u bytes)", name.c_str(), static_cast<unsigned>(req->content_len));
    g_last_upload = name;
    g_uploads.fetch_add(1);
    return httpd_resp_sendstr(req, "ok");
}

esp_err_t HandleDelete(httpd_req_t* req) {
    std::string name;
    if (!QueryName(req, &name)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing name");
        return ESP_FAIL;
    }
    library::Remove(name);
    g_uploads.fetch_add(1);
    return httpd_resp_sendstr(req, "ok");
}

httpd_handle_t StartServer() {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.recv_wait_timeout = 15;
    httpd_handle_t server = nullptr;
    if (httpd_start(&server, &config) != ESP_OK) {
        return nullptr;
    }
    const httpd_uri_t routes[] = {
        {"/", HTTP_GET, HandleIndex, nullptr},
        {"/books", HTTP_GET, HandleBooks, nullptr},
        {"/upload", HTTP_POST, HandleUpload, nullptr},
        {"/delete", HTTP_POST, HandleDelete, nullptr},
    };
    for (const httpd_uri_t& route : routes) {
        httpd_register_uri_handler(server, &route);
    }
    return server;
}

void DrawScreen(const std::string& ip, int changes) {
    Canvas& canvas = Display::Get().canvas();
    canvas.Clear();
    ui::DrawHeader(canvas, "Upload books");
    canvas.Text(ui::kMargin, 40, "On a phone or computer on the same Wi-Fi, open:");
    const std::string url = "http://" + ip + "/";
    canvas.TextCentered(70, url.c_str(), FontSize::kLarge);
    canvas.Text(ui::kMargin, 120, "Send .txt, .epub or .fb2 files. EPUB/FB2 are");
    canvas.Text(ui::kMargin, 140, "converted to text by the browser.");
    size_t used = 0;
    size_t total = 0;
    library::Usage(&used, &total);
    char line[64];
    std::snprintf(line, sizeof(line), "Books: %u    Storage: %u / %u KB",
                  static_cast<unsigned>(library::List().size()),
                  static_cast<unsigned>(used / 1024), static_cast<unsigned>(total / 1024));
    canvas.Text(ui::kMargin, 180, line);
    if (changes > 0 && !g_last_upload.empty()) {
        canvas.Text(ui::kMargin, 204, ("Last received: " + g_last_upload).c_str());
    }
    ui::DrawFooter(canvas, "Press OK when done");
}

}  // namespace

void RunUploadApp() {
    WifiManager& wifi = WifiManager::Get();
    if (!wifi.IsConnected()) {
        ui::Message("Upload books", {"Wi-Fi is not connected.",
                                     "Open Wi-Fi settings and choose a network first."});
        return;
    }
    httpd_handle_t server = StartServer();
    if (server == nullptr) {
        ui::Message("Upload books", {"Could not start the web server."});
        return;
    }
    int seen = g_uploads.load();
    const int initial = seen;
    DrawScreen(wifi.Ip(), 0);
    Display::Get().Show(Refresh::kAuto);
    Board::Get().DrainButtons();

    while (true) {
        ButtonEvent event;
        if (ui::WaitButton(&event, pdMS_TO_TICKS(1000))) {
            if (event.button == Button::kOk ||
                (event.button == Button::kUp && event.action == ButtonAction::kLongPress)) {
                break;
            }
            continue;
        }
        const int now = g_uploads.load();
        if (now != seen) {
            seen = now;
            DrawScreen(wifi.Ip(), now - initial);
            Display::Get().Show(Refresh::kFast);
        }
    }
    httpd_stop(server);
}
