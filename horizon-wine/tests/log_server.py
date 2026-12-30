#!/usr/bin/env python3
"""GitHub as far as source/log_upload.c asks it, on 127.0.0.1, for the tests:
log_server.py PORT_FILE FOLDER. What is put into a repository is written below
FOLDER; every request goes to FOLDER/requests.txt, a line of JSON each."""
import base64
import http.server
import json
import os
import sys

FOLDER = sys.argv[2]
tries = {}


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def reply(self, status, value):
        data = json.dumps(value).encode()
        self.send_response(status)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def note(self, commit=None):
        with open(os.path.join(FOLDER, 'requests.txt'), 'a', encoding='utf-8') as log:
            log.write(json.dumps({'method': self.command, 'path': self.path, 'commit': commit,
                                  'agent': self.headers['User-Agent']}) + '\n')

    def refused(self):
        if self.headers['Authorization'] != 'Bearer token-of-the-logs':
            self.reply(401, {'message': 'Bad credentials', 'status': '401'})
            return True
        return False

    def do_GET(self):
        self.note()
        if self.refused():
            return
        repo = self.path.removeprefix('/repos/')
        if repo == 'me/moved':
            self.send_response(301)
            self.send_header('Location', '/repos/me/logs')
            self.send_header('Content-Length', '0')
            self.end_headers()
        elif repo in ('me/logs', 'me/public', 'me/read', 'me/odd'):
            value = {'id': 1, 'name': 'x', 'private': repo != 'me/public',
                     'owner': {'login': 'me', 'private': True, 'message': 'no'}, 'description': None, 'size': 0,
                     'permissions': {'admin': False, 'push': repo != 'me/read', 'pull': True}}
            if repo == 'me/odd':
                del value['private']
            self.reply(200, value)
        else:
            self.reply(404, {'message': 'Not Found'})

    def do_PUT(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        self.note(body['message'])
        if self.refused():
            return
        path = self.path.removeprefix('/repos/me/logs/contents/')
        assert path != self.path and '..' not in path and set(body) == {'message', 'content'}, self.path
        tries[path] = tries.get(path, 0) + 1
        if path.startswith('forbidden/'):
            return self.reply(403, {'message': 'Resource not accessible by personal access token'})
        if path.startswith('limit/'):
            return self.reply(403, {'message': 'You have exceeded a secondary rate limit'})
        if path.startswith('conflict/') and tries[path] == 1:
            return self.reply(409, {'message': 'is at 1 but expected 2'})
        target = os.path.join(FOLDER, path)
        if os.path.exists(target):
            return self.reply(422, {'message': 'Invalid request.\n\n"sha" wasn\'t supplied.'})
        os.makedirs(os.path.dirname(target), exist_ok=True)
        with open(target, 'wb') as out:
            out.write(base64.b64decode(body['content'], validate=True))
        if path.startswith('lost/'):   # written, but its answer never comes
            self.close_connection = True
            self.connection.close()
            return
        self.reply(201, {'content': {'path': path}, 'commit': {'message': body['message']}})


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
with open(sys.argv[1] + '.new', 'w') as port:
    port.write(str(server.server_address[1]))
os.rename(sys.argv[1] + '.new', sys.argv[1])
server.serve_forever()
