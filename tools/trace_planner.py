"""Record the real planner pipeline and build an offline, expandable call graph.

Run: .venv/bin/python tools/trace_planner.py --root ~/Downloads
Artifacts are local: metrics/planner-trace/{trace.jsonl,trace.html,plan.json}.
"""
from __future__ import annotations

import argparse
from dataclasses import fields, is_dataclass
import itertools
import json
import linecache
from pathlib import Path
import sys
import threading
import time
import traceback

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO))
# Files whose line-by-line local-variable changes are recorded.
DECISION_FILES = {'app/core/planner.py', 'app/core/grouping.py'}


def snapshot(value, depth=0, *, items=40, chars=8000):
    """Bound evidence and large containers; mark every truncation explicitly."""
    if value is None or isinstance(value, (bool, int, float)):
        return value
    if isinstance(value, str):
        return value if len(value) <= chars else value[:chars] + f'… [{len(value)-chars} chars omitted]'
    if isinstance(value, Path):
        return str(value)
    if depth >= 5:
        return f'<{type(value).__name__}; depth limit>'
    def nested(item):
        return snapshot(item, depth + 1, items=items, chars=chars)
    if isinstance(value, dict):
        result = {str(k): nested(v) for k, v in itertools.islice(value.items(), items)}
        if len(value) > items:
            result['… omitted items'] = len(value) - items
        return result
    if isinstance(value, (list, tuple, set, frozenset)):
        result = [nested(v) for v in itertools.islice(value, items)]
        if len(value) > items:
            result.append(f'… [{len(value)-items} items omitted]')
        return result
    if is_dataclass(value) and not isinstance(value, type):
        return {field.name: nested(getattr(value, field.name)) for field in fields(value)}
    return f'<{type(value).__module__}.{type(value).__qualname__}>'


class Recorder:
    def __init__(self, output, items=40, chars=8000):
        self.output = output
        self.items, self.chars = items, chars
        self.lock = threading.RLock()
        self.ids = itertools.count(1)
        self.active = {}
        self.locations = {}
        self.started = time.monotonic()
        self.stream = (output / 'trace.jsonl').open('w', encoding='utf-8')

    def emit(self, **event):
        with self.lock:
            event.update(t=round(time.monotonic() - self.started, 6), thread=threading.get_ident())
            self.stream.write(json.dumps(event, ensure_ascii=False) + '\n')
            self.stream.flush()

    def values(self, frame):
        return {k: snapshot(v, items=self.items, chars=self.chars)
                for k, v in frame.f_locals.copy().items()
                if k != 'self' and not callable(v) and not k.startswith('__')}

    def trace(self, frame, event, arg):
        module = frame.f_globals.get('__name__', '')
        if not module.startswith('app.'):
            return None
        # Comprehension frames have no useful function boundary and can dominate the trace.
        if frame.f_code.co_name in {'<listcomp>', '<dictcomp>', '<setcomp>', '<genexpr>'}:
            return None
        with self.lock:
            key = id(frame)
            if event == 'call':
                parent = frame.f_back
                while parent is not None and id(parent) not in self.active:
                    parent = parent.f_back
                call = next(self.ids)
                values = self.values(frame)
                self.active[key] = {'id': call, 'values': values, 'line': frame.f_lineno}
                if frame.f_code not in self.locations:
                    filename = str(Path(frame.f_code.co_filename).resolve().relative_to(REPO))
                    name = getattr(frame.f_code, 'co_qualname', frame.f_code.co_name)
                    self.locations[frame.f_code] = filename, name
                filename, name = self.locations[frame.f_code]
                self.emit(event='call', id=call, parent=self.active[id(parent)]['id'] if parent else None,
                          function=module + '.' + name, file=filename, line=frame.f_lineno, inputs=values)
                # Lines/locals where decisions are made; call/return boundaries throughout the app.
                frame.f_trace_lines = filename in DECISION_FILES
            elif key in self.active:
                state = self.active[key]
                if event in {'line', 'return'}:
                    if self.locations[frame.f_code][0] in DECISION_FILES:
                        values = self.values(frame)
                        changes = {k: v for k, v in values.items() if k not in state['values'] or v != state['values'][k]}
                        removed = sorted(set(state['values']) - set(values))
                        if changes or removed:
                            self.emit(event='locals', id=state['id'], after_line=state['line'],
                                      next_line=frame.f_lineno, changes=changes, removed=removed)
                        state.update(values=values, line=frame.f_lineno)
                    if event == 'return':
                        self.emit(event='return', id=state['id'],
                                  value=snapshot(arg, items=self.items, chars=self.chars))
                        del self.active[key]
                elif event == 'exception':
                    self.emit(event='exception', id=state['id'], line=frame.f_lineno,
                              error=f'{arg[0].__name__}: {arg[1]}')
        return self.trace

    def finish(self, status):
        self.emit(event='status', **status)
        self.stream.close()
        render(self.output)


def render(output):
    """Rebuild a viewer from saved events, including an in-progress run."""
    events, calls = [], {}
    with (output / 'trace.jsonl').open(encoding='utf-8') as stream:
        for line in stream:
            try:
                event = json.loads(line)
            except json.JSONDecodeError:
                # A live writer can be halfway through the final line.
                break
            if event['event'] == 'call':
                calls[event['id']] = event
            call = calls.get(event.get('id'))
            if call and event['event'] in {'call', 'locals', 'exception'}:
                number = event.get('after_line', event.get('line'))
                event['source'] = linecache.getline(str(REPO / call['file']), number).strip()
            events.append(event)
    if not events or events[-1]['event'] != 'status':
        events.append({'event': 'status', 'result': 'in progress / partial snapshot'})
    # Escape '<' so evidence cannot terminate the JSON script element.
    payload = json.dumps(events, ensure_ascii=False).replace('<', '\\u003c')
    (output / 'trace.html').write_text(HTML.replace('EVENT_DATA', payload), encoding='utf-8')


HTML = r'''<!doctype html><meta charset="utf-8"><title>Planner execution trace</title>
<style>
body{font:14px system-ui;background:#101827;color:#dfe9f5;margin:24px}h1{font-size:24px}
input,button{background:#26374e;color:inherit;border:1px solid #6380a0;border-radius:5px;padding:8px;margin-right:8px}
.layout{display:grid;grid-template-columns: minmax(400px,1fr) minmax(400px,1fr);gap:24px}
#tree,#detail{height:78vh;overflow:auto;background:#162235;padding:16px;border-radius:8px}
details{margin-left:16px;border-left:1px solid #526887;padding-left:12px}summary{cursor:pointer;padding:5px;white-space:nowrap}
summary:hover{background:#304862}pre{white-space:pre-wrap;overflow-wrap:anywhere;font-size:12px}
.muted{color:#a4bbd1}#detail{position:sticky;top:10px}a{color:#83c9ff}
</style><h1>Planner: actual execution call graph</h1>
<p id="status"></p><p class="muted">Expand a call to follow its children; click its name for input, return, exceptions and planner variable changes.
AI request prompts and raw replies appear under AIRuntime._generate and LLMServer.chat.
Native C++ and third-party internals are outside this Python trace. Collection/string/depth limits are explicitly marked.
Parallel worker roots are shown separately with thread IDs; timestamps establish execution order.</p>
<p><input id="query" placeholder="Find function or input text"><button id="search">Find</button><button id="collapse">Collapse all</button>
<label><input type="checkbox" id="focus" checked>Pipeline functions only</label></p>
<div class="layout"><div id="tree"></div><div id="detail">Select a function.</div></div>
<script type="application/json" id="data">EVENT_DATA</script><script>
const events=JSON.parse(document.getElementById('data').textContent),calls=new Map();
for(const e of events){if(e.event==='call')calls.set(e.id,{...e,events:[],children:[]});else if(calls.has(e.id))calls.get(e.id).events.push(e)}
const status=events.findLast(e=>e.event==='status');document.getElementById('status').textContent=JSON.stringify(status);
function show(c){const target=document.getElementById('detail');target.replaceChildren();const h=document.createElement('h2');h.textContent=c.function;target.append(h);
const p=document.createElement('p');p.textContent=`${c.file}:${c.line} | thread ${c.thread} | started ${c.t}s`;target.append(p);
const pre=document.createElement('pre');pre.textContent=JSON.stringify({inputs:c.inputs,events:c.events},null,2);target.append(pre)}
function node(c){const d=document.createElement('details');d.id='call-'+c.id;const s=document.createElement('summary');
const end=c.events.findLast(e=>e.event==='return');s.textContent=`${c.t.toFixed(3)}s  ${c.function}  ${end?'['+(end.t-c.t).toFixed(3)+'s]':'[unfinished]'}  #${c.id}`;
s.onclick=()=>show(c);d.append(s);let loaded=false;d.ontoggle=()=>{if(d.open&&!loaded){loaded=true;for(const child of c.children)d.append(node(child))}};return d}
const tree=document.getElementById('tree');
function rebuild(){const focus=document.getElementById('focus').checked,visible=new Set(),roots=[];
for(const c of calls.values()){c.children=[];
const f=c.function;
if(!focus||(/^app\.core\.planner\.Planner\./.test(f)&&!f.includes('<locals>')&&!f.endsWith('.check'))
||/^app\.ai\.runtime\.AIRuntime\./.test(f)&&!['slots','available','model_cache_key','backend_label'].some(x=>f.endsWith('.'+x))
||/^app\.core\.grouping\.Grouping\./.test(f)&&!f.includes('<locals>')
||/\.(FolderPolicy\.(scan|classify)|Preparation\.(prepare|read)|Scanner\.scan|Validator\.validate_plan)$/.test(f)
||/\.extract_evidence$/.test(f))visible.add(c.id)}
for(const c of calls.values()){if(!visible.has(c.id))continue;let p=calls.get(c.parent);while(p&&!visible.has(p.id))p=calls.get(p.parent);
(p?p.children:roots).push(c)}
tree.replaceChildren();for(const c of roots)tree.append(node(c))}
document.getElementById('focus').onchange=rebuild;rebuild();
document.getElementById('collapse').onclick=()=>tree.querySelectorAll('details').forEach(d=>d.open=false);
document.getElementById('search').onclick=()=>{const q=document.getElementById('query').value.toLowerCase();if(!q)return;
const hits=[...calls.values()].filter(c=>JSON.stringify([c.function,c.inputs,c.events]).toLowerCase().includes(q));
tree.replaceChildren();for(const c of hits.slice(0,200))tree.append(node(c));
if(!hits.length)tree.textContent='No matches. Reload to restore the full tree.'};
</script>'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=Path, default=Path.home() / 'Downloads')
    parser.add_argument('--output', type=Path, default=REPO / 'metrics/planner-trace')
    parser.add_argument('--items', type=int, default=40, help='Maximum items per captured container')
    parser.add_argument('--chars', type=int, default=8000, help='Maximum characters per captured string')
    parser.add_argument('--render', action='store_true', help='Rebuild viewer from --output/trace.jsonl without running AI')
    args = parser.parse_args()
    root, output = args.root.expanduser().resolve(), args.output.expanduser().resolve()
    if args.render:
        render(output)
        print(f'Trace: {output / "trace.html"}')
        return 0
    if output.is_relative_to(root):
        parser.error('Trace output must be outside the folder being scanned')
    if args.items < 1 or args.chars < 1:
        parser.error('--items and --chars must be positive')
    output.mkdir(parents=True, exist_ok=True)
    # Imports are outside the trace so the graph starts at service construction.
    from app.bootstrap import AppContext
    from app.config import AppConfig
    from app.core.planner import Planner
    recorder = Recorder(output, args.items, args.chars)
    previous, thread_previous = sys.gettrace(), threading.gettrace()
    context = None
    status = {'result': 'error', 'root': str(root), 'items_limit': args.items, 'chars_limit': args.chars}
    try:
        sys.settrace(recorder.trace)
        threading.settrace(recorder.trace)
        context = AppContext(AppConfig())
        planner = Planner(context.runtime, lambda message: print(message, flush=True),
                          cache_path=context.config.app_data_dir / 'organizer_cache.db')
        inventory, plan = planner.scan(root)
        (output / 'plan.json').write_text(json.dumps(snapshot(plan, items=100000, chars=1000000),
                                                    ensure_ascii=False, indent=2), encoding='utf-8')
        status.update(result='complete', files=inventory.total_files, moves=len(plan.actions), held=plan.excluded_count)
    except BaseException as error:
        status['error'] = f'{type(error).__name__}: {error}'
        traceback.print_exc()
    finally:
        try:
            if context is not None:
                context.shutdown()
        finally:
            sys.settrace(previous)
            threading.settrace(thread_previous)
            recorder.finish(status)
    print(f'Trace: {output / "trace.html"}', flush=True)
    return 0 if status['result'] == 'complete' else 1


if __name__ == '__main__':
    raise SystemExit(main())
