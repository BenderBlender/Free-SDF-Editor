"""gen.py — ONE picture from the producer's own image plugin (M:/Neyrosety/Codex-Cloude_Genaration_Plugin, MCP server «codex-images»)
for a session or an agent that has no native `mcp__codex-images__*` tools (Claude Code sessions, their subagents). 01.11.2026; the producer:
«Наш плагин для 2д генерации тебе доступен? Агент скупльтор сможешь сгенерировать себе необходимы картинки…». Same server, same
backends as the plugin itself: codex (ChatGPT image generation through Codex, no browser), browser (chatgpt.com in his Chrome, the
«Cloude» project), aistudio (Nano Banana 2.1 / Pro in AI Studio in his Chrome, 1K/2K/4K). One run = one job, polled to the end.
  python -X utf8 tools/imagegen/gen.py --status
  python -X utf8 tools/imagegen/gen.py --backend codex|browser|aistudio --prompt "…" [--ref a.png --ref b.png]
        [--out DIR] [--name STEM] [--chat-url URL] [--aistudio-url URL] [--model gemini-nano-banana-2.1] [--resolution 2K]
        [--aspect 16:9] [--thinking High] [--minutes 15]
Writes DIR/STEM_<n>.<ext> + DIR/STEM.json (prompt, backend, refs, the result: conversation_url to CONTINUE the same chat next time).
Rules (the producer's): every job spends his subscription — purposeful, never an automatic retry; ≥ 2 attempts for anything that matters
(a second run, not a retry loop); check each result at full size before using it; what is sent (prompt, reference pictures) goes to
OpenAI / Google — never private files, passwords or his e-mail."""
import json
import os
import shutil
import subprocess
import sys
import time

PLUGIN = r'M:\Neyrosety\Codex-Cloude_Genaration_Plugin'
# (21.11, Conept-Art-3D-Modeler: ported from the old project Hollywood3/tools/imagegen; results stay in THIS project on M:)
DEFAULT_OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), 'generated', 'images')
NODE = r'C:\Program Files\nodejs\node.exe'


class Server:
    def __init__(self, out):
        env = dict(os.environ, CODEX_IMAGE_CODEX_PATH='auto', CODEX_IMAGE_OUTPUT_DIR=out)
        self.p = subprocess.Popen([NODE, os.path.join(PLUGIN, 'bundle', 'server.cjs')], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
        self.n = 0
        self.rpc('initialize', {'protocolVersion': '2025-06-18', 'capabilities': {}, 'clientInfo': {'name': 'h3-gen', 'version': '1'}})
        self.send({'jsonrpc': '2.0', 'method': 'notifications/initialized'})

    def send(self, m):
        self.p.stdin.write((json.dumps(m) + '\n').encode('utf-8'))
        self.p.stdin.flush()

    def rpc(self, method, params):
        self.n += 1
        self.send({'jsonrpc': '2.0', 'id': self.n, 'method': method, 'params': params})
        while True:
            line = self.p.stdout.readline()
            if not line:
                raise RuntimeError('the plugin server closed: ' + self.p.stderr.read().decode('utf-8', 'replace')[-1500:])
            r = json.loads(line)
            if r.get('id') == self.n:
                return r

    def call(self, name, args):
        r = self.rpc('tools/call', {'name': name, 'arguments': args})
        res = r.get('result') or {}
        text = ' '.join(c.get('text', '') for c in res.get('content', []) if c.get('type') == 'text')
        try:
            data = json.loads(text)
        except Exception:
            data = {'text': text}
        if res.get('isError') or 'error' in r:
            raise RuntimeError(f'{name}: {text or r.get("error")}')
        return data

    def close(self):
        try:
            self.p.stdin.close()
            self.p.wait(20)
        except Exception:
            self.p.kill()


def files_in(d):
    return {f: os.path.getmtime(os.path.join(d, f)) for f in os.listdir(d)} if os.path.isdir(d) else {}


# The producer's Chrome and the profile that loads the plugin's extension (found 11.11 in that profile's Preferences; the other
# profiles do not load it). A Chrome that is already running takes the call and only opens a window in that profile.
CHROME = r'C:\Program Files\Google\Chrome\Application\chrome.exe'
CHROME_PROFILE = 'Profile 1'


def wait_connected(s, seconds):
    st = s.call('browser_status', {})
    for _ in range(int(seconds // 3)):
        if st.get('connected'):
            break
        time.sleep(3)
        st = s.call('browser_status', {})
    return st


def open_bridge(s, wait_busy):
    """Start this server's bridge. Only ONE plugin server can own the bridge port: while another gen.py (another session's
    generation) holds it, the plugin answers «Порт связи с Chrome занят» — that is a queue, not a broken Chrome (11.11: a status
    check crashed on it while the Pixel Match session was generating). Wait for the port up to wait_busy seconds."""
    deadline, told = time.time() + wait_busy, False
    while True:
        try:
            s.call('open_chatgpt_browser', {})
            return True
        except RuntimeError as e:
            if 'занят' not in str(e):
                raise
            if time.time() >= deadline:
                return False
            if not told:
                print('мост к Chrome занят другим заданием плагина (идёт чужая генерация) — жду очереди', flush=True)
                told = True
            time.sleep(15)


def ensure_bridge(s, wait_busy=0):
    """Get the plugin's Chrome extension connected WITHOUT the producer (11.11, he: «Откуда такой вопрос? Мы ведь пользуемся хромом
    в браузере? Через плагин» → «Это надо исправить, что бы системы могла сами туда входить без лишней бюрократии»). A fresh plugin
    server never starts its bridge by itself, so a bare browser_status said «connected: false» every time and a session asked him to
    open Chrome. Steps: the bridge (no tab, no generation) → 30 s for the extension → if still nothing, open his Chrome in the
    extension's profile → 60 s more. Only a REAL failure after that reaches him (a closed or disabled extension, a lost sign-in —
    a sign-in is always his: we never type logins or passwords)."""
    st = s.call('browser_status', {})
    if st.get('connected'):
        return st
    if not open_bridge(s, wait_busy):
        return {'connected': False, 'busy': True}
    st = wait_connected(s, 30)
    if st.get('connected') or not os.path.exists(CHROME):
        return st
    print(f'расширение молчит 30 с — открываю Chrome продюсера, профиль «{CHROME_PROFILE}» (там стоит расширение плагина)', flush=True)
    subprocess.Popen([CHROME, f'--profile-directory={CHROME_PROFILE}'], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                     stderr=subprocess.DEVNULL, close_fds=True,
                     creationflags=getattr(subprocess, 'DETACHED_PROCESS', 0) | getattr(subprocess, 'CREATE_NEW_PROCESS_GROUP', 0))
    return wait_connected(s, 60)


# Paths that mark a picture as a RENDER OF OUR OWN MODEL (a clay, a bake, a turned view, a cut-out of one). Such a picture alone is a
# weak source: the generator copies its blur, its baked light and its mesh's mistakes. The producer 2026-10-24 / 25 (restore a new view
# with the original as the detail source; the dark shape) and AGAIN 2026-11-05 (P-147: the grid test got a bare truth render —
# «почему ты выбрала этот референс…»; «можно постараться улучшить если попросить модель генерации изображений использовать исходные
# референсы в качестве источника деталей для восстановления повернутой модели») → a render goes in only WITH an original reference
# (a second --ref), or with --no-detail-ref "<why>" saying why not (a pure shape test, a deliberate control branch).
RENDER_MARKS = ('src_black', 'src_rgba', 'render', 'clay', 'views_baked', 'views_projected', 'uf_objects', 'dark_shape', 'turned')


def refuse_bare_render(a, refs):
    looks = [r for r in refs if any(m in r.replace('\\', '/').lower() for m in RENDER_MARKS)]
    if looks and len(refs) == len(looks) and '--no-detail-ref' not in a:
        sys.exit('REFUSED (P6·P7, cards/references.md «A NEW VIEW … restore it with the original as the detail source»): every '
                 f'reference is a render of our own model ({", ".join(os.path.basename(r) for r in looks)}). Add the original '
                 'reference (the hero picture, the upscale) as another --ref and say in the prompt «image 1 = pose, camera, framing; '
                 'image 2 = the source of detail» — or pass --no-detail-ref "<why>" for a deliberate control.')


def main():
    a = sys.argv[1:]
    opt = lambda k, d=None: a[a.index(k) + 1] if k in a else d
    refuse_bare_render(a, [os.path.abspath(a[i + 1]) for i, x in enumerate(a) if x == '--ref'])
    out = os.path.abspath(opt('--out', DEFAULT_OUT))
    os.makedirs(out, exist_ok=True)
    s = Server(out)
    try:
        if '--status' in a:
            br = ensure_bridge(s)                       # (11.11: the same path a real job takes — see ensure_bridge)
            print(json.dumps({'codex': s.call('codex_status', {}), 'browser': br}, ensure_ascii=False, indent=1))
            if br.get('busy'):
                print('Мост к Chrome занят другим заданием плагина (идёт чужая генерация): Chrome работает, это очередь, '
                      'не к продюсеру. Задание с --backend browser|aistudio само дождётся очереди (до 20 мин).')
            elif not br.get('connected'):
                print(f'Расширение плагина не подключилось и после открытия Chrome («{CHROME_PROFILE}»): оно выключено или '
                      'удалено в Chrome — это к продюсеру.')
            return 0
        backend = opt('--backend', 'codex')
        refs = [os.path.abspath(a[i + 1]) for i, x in enumerate(a) if x == '--ref']
        body = {'backend': backend, 'prompt': opt('--prompt', '')}
        if refs:
            body['reference_images'] = refs
        for k, key in (('--chat-url', 'chat_url'), ('--aistudio-url', 'aistudio_url'), ('--model', 'model'),
                       ('--resolution', 'resolution'), ('--aspect', 'aspect_ratio'), ('--project', 'project'),
                       ('--thinking', 'thinking_level')):          # (aistudio: Minimal | Medium | High — 06.11, the producer:
                                                                   #  «режим 4K с высоким уровнем размышления»)
            if opt(k):
                body[key] = opt(k)
        if backend in ('browser', 'aistudio'):
            br = ensure_bridge(s, wait_busy=20 * 60)
            if br.get('busy'):
                raise RuntimeError('мост к Chrome 20 минут занят другим заданием плагина — чужая генерация не кончается; '
                                   'проверьте, не завис ли другой gen.py (порт 48763)')
            if not br.get('connected'):
                raise RuntimeError(f'расширение плагина не подключилось и после открытия Chrome («{CHROME_PROFILE}»): оно выключено '
                                   'или удалено в Chrome — это к продюсеру')
        before = files_in(out)
        job = s.call('generate_image', body)
        jid = job.get('job_id') or job.get('id')
        print('job', jid, backend, flush=True)
        deadline = time.time() + 60 * float(opt('--minutes', 15))
        res = {}
        while time.time() < deadline:
            res = s.call('get_image_result', {'job_id': jid, 'wait_seconds': 20, 'include_image': False})
            st = str(res.get('status') or res.get('state') or '')
            print('  ', st, (res.get('message') or '')[:120], flush=True)
            if st in ('completed', 'done', 'failed', 'error', 'cancelled', 'canceled'):
                break
        # (the codex backend reports its files in result.images[].path — 01.11, the first real run took the folder listing instead
        #  and swept in its .work folder; the listing stays only as the last resort, files only)
        saved = [i.get('path') for i in (res.get('images') or []) if isinstance(i, dict) and isinstance(i.get('path'), str)]
        saved = saved or [p for p in (res.get('saved_paths') or res.get('files') or res.get('paths') or []) if isinstance(p, str)]
        if not saved:
            saved = [os.path.join(out, f) for f, t in files_in(out).items()
                     if before.get(f) != t and not f.endswith('.json') and not f.startswith('.') and os.path.isfile(os.path.join(out, f))]
        stem = opt('--name')
        final = []
        for k, p in enumerate(sorted(saved), 1):
            if stem and os.path.isfile(p):
                q = os.path.join(out, f'{stem}_{k}{os.path.splitext(p)[1]}')
                if os.path.abspath(p) != q:
                    shutil.copy2(p, q)
                final.append(q)
            else:
                final.append(p)
        log = {'backend': backend, 'prompt': body['prompt'], 'refs': refs, 'job': jid, 'result': res, 'files': final,
               'when': time.strftime('%Y-%m-%d %H:%M:%S')}
        json.dump(log, open(os.path.join(out, (stem or f'job_{jid}') + '.json'), 'w', encoding='utf-8'), ensure_ascii=False, indent=1)
        print('FILES', json.dumps(final, ensure_ascii=False))
        print('CONTINUE', res.get('conversation_url') or res.get('aistudio_url') or '')
        return 0 if final else 1
    finally:
        s.close()


if __name__ == '__main__':
    sys.exit(main())
