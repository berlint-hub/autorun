const repository = 'berlint-hub/autorun';
const releaseId = '487931537'; // winetest-log-inbox, never a code release.
const maxBytes = 64 * 1024 * 1024;
const managed = /^winetest-logs-\d{13}-[a-f0-9-]{36}\.zip$/;

async function authorized(header, key) {
    if (!key || key.length < 32 || !header?.startsWith('Bearer ')) return false;
    const hash = async (value) => new Uint8Array(await crypto.subtle.digest('SHA-256', new TextEncoder().encode(value)));
    const [actual, expected] = await Promise.all([hash(header.slice(7)), hash(key)]);
    let mismatch = 0;
    for (let i = 0; i < expected.length; i++) mismatch |= actual[i] ^ expected[i];
    return mismatch === 0;
}

export default {
    async fetch(request, env) {
        if (new URL(request.url).pathname !== '/logs' || request.method !== 'PUT')
            return new Response('Not found', { status: 404 });
        if (!await authorized(request.headers.get('Authorization'), env.UPLOAD_KEY))
            return new Response('Unauthorized', { status: 401 });
        if (!env.GITHUB_RELEASE_TOKEN) return new Response('Inbox not configured', { status: 503 });
        const length = Number(request.headers.get('Content-Length'));
        if (request.headers.get('Content-Type') !== 'application/zip' ||
            !Number.isSafeInteger(length) || length < 22 || length > maxBytes)
            return new Response('Invalid ZIP type or size', { status: 400 });
        const headers = {
            Authorization: `Bearer ${env.GITHUB_RELEASE_TOKEN}`,
            Accept: 'application/vnd.github+json',
            'User-Agent': 'Winetest-log-inbox',
            'X-GitHub-Api-Version': '2022-11-28',
        };
        const release = `https://api.github.com/repos/${repository}/releases/${releaseId}`;
        try {
            const previous = await fetch(`${release}/assets?per_page=100`, { headers, redirect: 'error' });
            if (!previous.ok) return new Response('Inbox unavailable', { status: 502 });
            const assets = await previous.json();
            if (!Array.isArray(assets)) return new Response('Inbox unavailable', { status: 502 });
            const name = `winetest-logs-${Date.now()}-${crypto.randomUUID()}.zip`;
            // Preserve the previous successful upload until GitHub accepts the new one.
            const stream = new FixedLengthStream(length);
            const piping = request.body.pipeTo(stream.writable);
            // Observe errors even if the upstream server exits before consuming the body.
            piping.catch(() => {});
            const uploaded = await fetch(`https://uploads.github.com/repos/${repository}/releases/${releaseId}/assets?name=${name}`, {
                method: 'POST', redirect: 'error',
                headers: { ...headers, 'Content-Type': 'application/zip', 'Content-Length': String(length) },
                body: stream.readable,
            });
            if (uploaded.status !== 201) return new Response('GitHub upload failed', { status: 502 });
            await piping;
            await uploaded.body?.cancel();
            // Only delete assets from the pre-upload snapshot and managed names.
            // If uploads overlap, readers can still select the newest by name.
            await Promise.allSettled(assets.filter(asset => managed.test(asset.name) && Number.isSafeInteger(asset.id))
                .map(async asset => {
                    const response = await fetch(`https://api.github.com/repos/${repository}/releases/assets/${asset.id}`,
                        { method: 'DELETE', headers, redirect: 'error' });
                    await response.body?.cancel();
                }));
            return new Response('Uploaded', { status: 201 });
        } catch {
            return new Response('Inbox unavailable', { status: 502 });
        }
    },
};
