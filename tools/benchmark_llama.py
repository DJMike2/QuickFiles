#!/usr/bin/env python3
"""Benchmark owned llama-server processes without touching user files or other servers.

Optionally supply --variants as a JSON file containing
[{"name": "baseline", "args": []}, ...]. A variant may also set "binary".
Variants append command-line flags to the application's command. Each round reverses
their order to reduce thermal/order bias. Results include raw responses and timings.
"""
from concurrent.futures import ThreadPoolExecutor
import argparse
import hashlib
import json
from pathlib import Path
import socket
import subprocess
import sys
import time
import urllib.request

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from app.ai.llm_server import LLMServer, REQUEST_TIMEOUT, engine_environment
from app.ai.prompts import FILE_PROMPT
from app.ai.runtime import FILE_SCHEMA, FILE_TOKENS, _valid

CASES = [
    'File: CS240_week3_notes.pdf\nType: PDF\nText: CS240 Data Structures. Week 3: binary trees and traversal.',
    'File: invoice_1042.pdf\nType: PDF\nText: Acme Landscaping. Invoice 1042. Garden maintenance, total $240.',
    'File: Kyoto_hotel_booking.pdf\nType: PDF\nText: Kyoto trip. Hotel reservation for three nights.',
    'File: budget.xlsx\nType: spreadsheet\nText: Project Aurora: materials, labor, projected and actual costs.',
    'File: lasagna.txt\nType: text\nText: Lasagna recipe. Ingredients: pasta, tomato, cheese. Bake 45 minutes.',
    'File: IMG_2041.jpg\nType: image\nText: Family standing on a beach beside the ocean.',
    'File: BIO110_lab2.docx\nType: document\nText: BIO110 Lab 2. Cell microscopy observations and measurements.',
    'File: meeting_notes.txt\nType: text\nText: Project Aurora. Review launch schedule and outstanding tasks.',
]


def request(port, endpoint, payload=None):
    req = urllib.request.Request(f'http://127.0.0.1:{port}/{endpoint}',
        data=None if payload is None else json.dumps(payload).encode(),
        headers={'Content-Type': 'application/json'})
    with urllib.request.urlopen(req, timeout=REQUEST_TIMEOUT if payload is not None else 180) as response:
        return json.load(response)


def run_variant(args, variant, round_index, output):
    settings = json.loads((Path(__file__).resolve().parents[1] / 'models/settings.json').read_text())['runtime']
    if args.backend != 'cuda':
        settings['parallel'] = 1
    server = LLMServer(None, args.model, settings, mmproj=args.mmproj)
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        server.port = sock.getsockname()[1]
    binary = Path(variant.get('binary', args.binary)).resolve(strict=True)
    command = server._command(binary, 0 if args.backend == 'cpu' else settings['n_gpu_layers'])
    # Some llama.cpp flags accumulate rather than overriding an earlier value.
    # Remove the application's value before supplying an experimental one.
    for flag in variant['args']:
        if flag.startswith('--') and flag in command:
            index = command.index(flag)
            del command[index:index + (2 if index + 1 < len(command)
                                      and not command[index + 1].startswith('--') else 1)]
    command += variant['args']
    log_path = output.parent / f'{output.stem}-{round_index}-{variant["name"]}.log'
    with log_path.open('wb') as log:
        process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT,
                                   env=engine_environment(binary), cwd=binary.parent)
        try:
            deadline = time.monotonic() + 180
            while True:
                if process.poll() is not None or time.monotonic() > deadline:
                    raise RuntimeError(f'Server failed to start; see {log_path}')
                try:
                    request(server.port, 'health')
                    break
                except OSError:
                    time.sleep(.2)
            if '--spec-type' in command:
                expected_speculation = command[command.index('--spec-type') + 1] != 'none'
                slots = request(server.port, 'slots')
                if any(slot['speculative'] != expected_speculation for slot in slots):
                    raise RuntimeError('Server speculative mode does not match the requested variant')

            def complete(case):
                payload = {'messages': [{'role': 'system', 'content': FILE_PROMPT},
                                       {'role': 'user', 'content': case}],
                    'max_tokens': FILE_TOKENS, 'temperature': 0, 'seed': 42,
                    'top_p': .8, 'top_k': 20, 'min_p': 0,
                    'chat_template_kwargs': {'enable_thinking': False},
                    'cache_prompt': args.cache_prompt, 'json_schema': FILE_SCHEMA}
                start = time.perf_counter()
                response = request(server.port, 'v1/chat/completions', payload)
                elapsed = time.perf_counter() - start
                choice = response['choices'][0]
                valid = (choice['finish_reason'] == 'stop'
                         and not choice['message'].get('reasoning_content')
                         and _valid(json.loads(choice['message']['content']), FILE_SCHEMA))
                return {'seconds': elapsed, 'valid': valid, 'response': response}

            # Warm both single-request and concurrent graph shapes.
            warmups = [f'File: warmup_{index}.txt\nType: text\nText: Meeting agenda for Project Orion.'
                       for index in range(args.concurrency)]
            complete(warmups[0])
            with ThreadPoolExecutor(args.concurrency) as pool:
                list(pool.map(complete, warmups))
            for concurrency in sorted({1, args.concurrency}):
                # On Windows Python 3.12, monotonic() can tick only every 15.6 ms.
                started = time.perf_counter()
                with ThreadPoolExecutor(concurrency) as pool:
                    results = list(pool.map(complete, CASES))
                elapsed = time.perf_counter() - started
                record = {'variant': variant['name'], 'round': round_index,
                    'command': command, 'concurrency': concurrency,
                    'elapsed_seconds': elapsed, 'requests_per_second': len(results) / elapsed,
                    'completion_tokens_per_second': sum(result['response']['usage']['completion_tokens']
                                                       for result in results) / elapsed,
                    'results': results}
                with output.open('a') as stream:
                    stream.write(json.dumps(record) + '\n')
                print(json.dumps({name: value for name, value in record.items()
                                  if name not in {'command', 'results'}}), flush=True)
        finally:
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('binary', 'model', 'mmproj', 'output'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--variants', type=Path)
    parser.add_argument('--backend', choices=('cuda', 'metal', 'cpu'), default='cuda')
    parser.add_argument('--rounds', type=int, default=2)
    parser.add_argument('--concurrency', type=int, help='Defaults to four for CUDA and one otherwise')
    parser.add_argument('--cache-prompt', action='store_true',
                        help='Enable the prompt reuse used by the application (default: cold prompts)')
    args = parser.parse_args()
    if args.concurrency is None:
        args.concurrency = 4 if args.backend == 'cuda' else 1
    if args.rounds < 1 or not 1 <= args.concurrency <= 4:
        parser.error('Use positive rounds and concurrency between 1 and 4')
    for name in ('binary', 'model', 'mmproj'):
        setattr(args, name, getattr(args, name).resolve(strict=True))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if args.output.exists():
        parser.error('Output already exists; choose a new file')
    variants = json.loads(args.variants.read_text()) if args.variants else [{'name': 'default', 'args': []}]
    with args.model.open('rb') as model_file:
        model_sha256 = hashlib.file_digest(model_file, 'sha256').hexdigest()
    metadata = {'model_sha256': model_sha256,
                'variants': variants, 'argv': sys.argv,
                'backend': args.backend,
                'gpu': subprocess.check_output(['nvidia-smi', '-q'], text=True) if args.backend == 'cuda' else None,
                'binary_versions': {str(binary): subprocess.check_output([str(binary), '--version'],
                    env=engine_environment(binary), stderr=subprocess.STDOUT, text=True)
                    for binary in {args.binary, *(Path(variant['binary']).resolve(strict=True)
                                                   for variant in variants if 'binary' in variant)}}}
    args.output.with_suffix('.metadata.json').write_text(json.dumps(metadata, indent=2))
    for index in range(args.rounds):
        for variant in (variants if index % 2 == 0 else variants[::-1]):
            run_variant(args, variant, index, args.output)


if __name__ == '__main__':
    main()
