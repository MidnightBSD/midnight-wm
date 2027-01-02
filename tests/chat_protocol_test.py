#!/usr/bin/env python3
# Copyright (c) 2026 Lucas Holt
# SPDX-License-Identifier: BSD-2-Clause
"""Bounded local HTTP fixtures; no external endpoint or user settings."""
import http.server
import json
import os
from pathlib import Path
import ssl
import subprocess
import sys
import tempfile
import threading
import time

requests = []
def estimate(text):
    """Mirror of the client's local estimate: three ASCII letters or digits per token, one per other byte."""
    tokens = run = 0
    for byte in text.encode():
        if byte < 128 and chr(byte).isalnum():
            run += 1
            continue
        tokens += (run + 2) // 3 + 1
        run = 0
    return tokens + (run + 2) // 3
class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        requests.append((self.path, self.headers.get('Authorization'), None))
        if self.path.startswith(('/dated/', '/no-delay/')):
            self.send_response(429)
            if self.path.startswith('/dated/'):
                self.send_header('Retry-After', self.date_time_string(time.time() + 120))
            self.end_headers()
            return
        if '/slow/' in self.path:
            time.sleep(1)
        if '/unauthorized/' in self.path:
            self.send_response(401)
            self.end_headers()
            return
        if '/redirect/' in self.path:
            self.send_response(302)
            self.send_header('Location', '/leaked')
            self.end_headers()
            return
        if self.path.endswith('/api/ps'):
            self.respond(json.dumps({'models': [
                {'name': 'fixture-running:latest', 'context_length': 3072},
                {'model': 'unrelated', 'context_length': 512},
                {'name': 'fixture-invalid', 'context_length': '2048'}]}).encode())
            return
        data = json.dumps({'data': [{'id': 'fixture'}, {'id': 'second'},
            {'id': 'fixture-running', 'context_length': 32768},
            {'id': 'fixture-metadata', 'contextWindow': 4096, 'supports_vision': False,
             'capabilities': ['tools', 'thinking']},
            {'id': 'fixture-invalid', 'context_length': -2},
            {'id': 'fixture-small', 'context_window': 2048}]}).encode()
        if '/malformed/' in self.path:
            data = b'{bad'
        if '/wrong-shape/' in self.path:
            data = b'{"data": 4}'
        if '/oversized/' in self.path:
            data = b' ' * (1024 * 1024 + 1)
        self.respond(data)

    def respond(self, data):
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        try:
            self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        requests.append((self.path, self.headers.get('Authorization'), body))
        if self.path.endswith('/tokenize'):
            # Only the /tokenizer prefix emulates llama.cpp: four bytes per token.
            if not self.path.endswith('/tokenizer/tokenize'):
                self.send_response(404)
                self.end_headers()
                return
            assert isinstance(body['content'], str) and len(body['content'].encode()) <= 16384
            self.respond(json.dumps({'tokens': [1] * ((len(body['content'].encode()) + 3) // 4)}).encode())
            return
        assert self.path.endswith('/v1/chat/completions')
        if self.path.startswith('/throttled/'):
            self.send_response(429)
            self.send_header('Retry-After', '30')
            self.end_headers()
            return
        model = body['model']
        summary = body['messages'][0]['content'].startswith('Summarize')
        assert body['stream'] == (not summary and model != 'fixture-buffered')
        if body['stream']:
            assert body['stream_options'] == {'include_usage': True}
        else:
            assert 'stream_options' not in body
        if model in ('fixture-json-usage', 'fixture-json-filtered'):
            choices = [] if model.endswith('usage') else [{'finish_reason': 'content_filter'}]
            self.respond(json.dumps({'choices': choices, 'usage': {'prompt_tokens': 120, 'completion_tokens': 30}}).encode())
            return
        if model.startswith('fixture-stream'):
            self.send_response(200)
            self.send_header('Content-Type', 'text/event-stream; charset=utf-8')
            self.end_headers()
            try:
                if model == 'fixture-stream-usage':
                    self.wfile.write(b'data: {"choices":[],"usage":{"prompt_tokens":120,"completion_tokens":30}}\n\ndata: [DONE]\n\n')
                    return
                self.wfile.write(b': ping\r\n\r\ndata: {"choices":[{"delta":{"role":"assistant","content":null}}]}\r\n\r\n')
                self.wfile.write(b'data: {"choices":\r\ndata: [{"delta":{"content":"Hi \xe6')
                time.sleep(.03)
                self.wfile.write(b'\xb5\xb7"}}]}\r\n\r')
                if model == 'fixture-stream-drop':
                    return
                if model == 'fixture-stream-error':
                    self.wfile.write(b'\ndata: {"error":{"message":"failed"}}\n\n')
                elif model == 'fixture-stream-invalid':
                    self.wfile.write(b'\ndata: {bad}\n\n')
                elif model == 'fixture-stream-huge':
                    self.wfile.write(b'\ndata: {"choices":[{"delta":{"content":"' + b'x' * 262144 + b'"}}]}\n\n')
                else:
                    time.sleep(.25)  # Separate first text from completion.
                    reason = 'content_filter' if model.endswith('filtered') else 'stop'
                    chunk = {'choices': [{'delta': {'content': '!'}, 'finish_reason': reason}]}
                    self.wfile.write(b'\ndata: ' + json.dumps(chunk).encode() + b'\n\n')
                    self.wfile.write(b'data: {"choices":[],"usage":{"prompt_tokens":120,"completion_tokens":30}}\n\n')
                self.wfile.write(b'data: [DONE]\n\n')
            except (BrokenPipeError, ConnectionResetError):
                pass
            return
        if body['model'] == 'fixture-small':
            assert 256 + sum(estimate(m['content']) + 32 for m in body['messages']) + body['max_tokens'] <= 2048
        assert 'tools' not in body
        if body['model'] == 'fixture-fail' and body['messages'][0]['content'].startswith('Summarize'):
            self.send_response(500)
            self.end_headers()
            return
        if body['model'] == 'fixture-cancel' and body['messages'][0]['content'].startswith('Summarize'):
            time.sleep(1)
        answer = 'Robin enjoys walking by the sea.' if 'Summarize' in body['messages'][0]['content'] else 'Hello Robin.'
        payload = {
            'choices': [{'message': {'role': 'assistant', 'content': answer, 'tool_calls': None}}],
            'usage': {'prompt_tokens': 120, 'completion_tokens': 30, 'total_tokens': 150},
        }
        if body['model'] == 'fixture-unmetered':
            del payload['usage']
        if body['model'] == 'fixture-timings':
            payload['timings'] = {'predicted_per_second': 42.5}
        self.respond(json.dumps(payload).encode())

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()
https_server = None
try:
    with tempfile.TemporaryDirectory(prefix='midnight-chat-protocol-') as root:
        env = os.environ.copy()
        cert_path = os.path.join(root, 'server.pem')
        key_path = os.path.join(root, 'server.key')
        subprocess.run([
            'openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes',
            '-keyout', key_path, '-out', cert_path, '-days', '1',
            '-subj', '/CN=127.0.0.1', '-addext', 'subjectAltName=IP:127.0.0.1,DNS:localhost'
        ], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        https_server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        ctx.load_cert_chain(certfile=cert_path, keyfile=key_path)
        https_server.socket = ctx.wrap_socket(https_server.socket, server_side=True)
        https_thread = threading.Thread(target=https_server.serve_forever, daemon=True)
        https_thread.start()
        env['MIDNIGHT_TEST_HTTPS_PORT'] = str(https_server.server_port)
        env['MIDNIGHT_TEST_HTTPS_CA'] = cert_path
        subprocess.run([sys.argv[1], 'http://127.0.0.1/v1', str(server.server_port), root], env=env, check=True, timeout=45)
        versions = json.loads((Path(root) / "data/boundary.json").read_text())
        assert versions['version'] == 2 and versions['threads'][0]['messages'][-1]['alternatives']
    assert any(body and body.get('model') == 'fixture-capped' and 0 < body['max_tokens'] < 128
               for _, _, body in requests), 'reply allowance exceeded remaining budget'
    assert not any('/over-budget/' in path for path, _, _ in requests), 'exhausted budget contacted server'
    assert sum(path == '/throttled/v1/chat/completions' for path, _, _ in requests) == 1
    for prefix in ('/dated/', '/no-delay/'):
        assert sum(path.startswith(prefix) for path, _, _ in requests) == 1, 'metadata rate limit ignored'
    contexts = [body['messages'] for _, _, body in requests if body and 'messages' in body]
    assert all('timestamp' not in m and 'alternatives' not in m for row in contexts for m in row)
    assert any(body and body.get('model') == 'fixture-stream' and body['max_tokens'] == 512
               for _, _, body in requests), 'model reply override ignored'
    assert all(sum(m['role'] == 'system' for m in row) == 1 for row in contexts)
    assert any(m['role'] == 'user' and 'Generated earlier summary' in m['content'] and
               'Robin enjoys walking by the sea.' in m['content'] for row in contexts for m in row)
    assert not any(path.startswith('/blank/') for path, _, _ in requests), 'blank message contacted server'
    assert any(body and 'messages' in body and body['messages'][-1]['content'] == '  \t海\n  '
               for _, _, body in requests), 'message formatting changed'
    assert any(auth is None and body for _, auth, body in requests)
    assert any(auth == 'Bearer fixture-secret' and body for _, auth, body in requests)
    assert not any(path == '/leaked' for path, _, _ in requests)
    assert any(body and 'messages' in body and 'Summarize' in body['messages'][0]['content'] for _, _, body in requests)
    assert sum(path == '/proxy/api/ps' for path, _, _ in requests) == 2, 'discovery cache'
    assert any(path == '/tokenizer/tokenize' for path, _, _ in requests), 'tokenizer calibration'
    print('PASS: HTTP and HTTPS (custom CA + opt-in ignore) requests verified')
finally:
    if https_server is not None:
        https_server.shutdown()
        https_server.server_close()
    server.shutdown()
    server.server_close()
