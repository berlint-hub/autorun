#!/usr/bin/env python3
"""A service for the launcher's AI help (source/ai_edit.c) to ask in the tests:
ai_server.py PORT_FILE LOG. It speaks OpenAI's chat completions and Anthropic's
messages on 127.0.0.1, answers what the tests' files and controls need, and
writes what it was asked to LOG, a line of JSON each."""
import http.server
import json
import os
import sys

FILE = """NOTE: Ni\u017e\u0161\u00ed stiny a rozli\u0161en\u00ed, aby hra b\u011b\u017eela rychleji.
```
2| Width=1280
3| Height=720
-4|
+5| Detail=0
```"""
CONTROLS = """NOTE: A shooter's layout: the triggers aim and shoot.
MODE = Keyboard
A = Space
ZR = Left click
LUP = W
RUP = Mouse up
PLUS = Esc
X = Nonsense
HOTBAR = L R
HOTBAR 1 LEFT = F5 : Quicksave"""


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        anthropic = 'x-api-key' in self.headers
        key = self.headers['x-api-key'] if anthropic else self.headers['Authorization']
        model = body['model']
        asked = body['messages'][-1]['content']
        with open(sys.argv[2], 'a', encoding='utf-8') as log:
            log.write(json.dumps({'headers': {k.lower(): v for k, v in self.headers.items()}, 'body': body}) + '\n')
        status, text = 200, CONTROLS if '\nThe controls now:\n' in asked else FILE
        reply = None
        if 'bad' in key:
            status, reply = 401, {'error': {'message': 'No auth credentials found', 'code': 401}}
        elif 'poor' in key:
            status, reply = 402, {'error': {'message': 'Insufficient credits', 'code': 402}}
        elif 'chain' in key and 'gemma' not in model:   # the third of the free ones
            if 'glm' in model:
                status, reply = 429, {'error': {'message': 'Rate limited upstream', 'code': 429}}
            else:
                reply = {'choices': [{'finish_reason': 'stop', 'message': {'content': ''}}]}
        elif 'cut' in key:
            reply = {'choices': [{'finish_reason': 'length', 'message': {'content': '2| Wid'}}]}
        elif anthropic and 'temperature' in body:
            status, reply = 400, {'type': 'error', 'error': {'message': 'temperature'}}
        if reply is None:
            reply = ({'type': 'message', 'content': [{'type': 'thinking', 'thinking': '', 'signature': 'x'},
                                                    {'type': 'text', 'text': text}], 'stop_reason': 'end_turn'}
                     if anthropic else
                     {'choices': [{'index': 0, 'finish_reason': 'stop', 'message': {'role': 'assistant', 'content': text}}]})
        data = json.dumps(reply).encode()
        self.send_response(status)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)


server = http.server.HTTPServer(('127.0.0.1', 0), Handler)
with open(sys.argv[1] + '.new', 'w') as f:
    f.write(str(server.server_port))
os.rename(sys.argv[1] + '.new', sys.argv[1])
server.serve_forever()
