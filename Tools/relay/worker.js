// Open-Planet road work relay (a Cloudflare Worker). The game sends a place's road work here (only when its player said
// yes to sharing); the relay checks it and puts it on GitHub as a release asset of the public store repo, where every
// game downloads it. The relay holds the GitHub key (a secret, GITHUB_TOKEN: a fine-grained token that can only write
// that one repo's contents), so no key is ever in the game.
//
// What it accepts: POST /upload, header X-Road-Work: <lat>_<lon>-<km>km-<road code> (the game's own name for the
// place), body a zip of at most MAX bytes holding only manifest.json and the two kinds of road work file. The first good
// upload for a name is kept; later ones for the same name are answered "already" and dropped.
//
// Where it goes: release code-<road code>-<lat floor>_<lon floor> (one per road code and 1-degree square: a release holds
// at most 1000 files), asset <name>.zip. The game works out the same two from the same name.

const NAME = /^(-?\d{1,2}\.\d{5})_(-?\d{1,3}\.\d{5})-(\d{1,2})km-([0-9a-f]{8})$/;
const FILE = /^([0-9a-f]{8}-[0-9a-f]{16}|laid[0-9a-f]{8}-streets)\.roadbin$/;
const MAX = 25 * 1024 * 1024;	// (a zip: Cape Town's is ~1 MB)
const MAX_FILE = 64 * 1024 * 1024;	// (one file unpacked)

export default {
	async fetch(request, env) {
		const url = new URL(request.url);
		if (request.method === 'GET' && url.pathname === '/') {
			return answer(200, 'Open-Planet road work relay');
		}
		if (request.method !== 'POST' || url.pathname !== '/upload') {
			return answer(404, 'not here');
		}
		// (one sender can't flood it: the Cloudflare rate limiting binding, when it is set up, per address)
		if (env.LIMITER) {
			const { success } = await env.LIMITER.limit({ key: request.headers.get('CF-Connecting-IP') || 'unknown' });
			if (!success) {
				return answer(429, 'too many, try later');
			}
		}
		const name = request.headers.get('X-Road-Work') || '';
		const parts = NAME.exec(name);
		if (!parts) {
			return answer(400, 'bad name');
		}
		const length = Number(request.headers.get('Content-Length') || '0');
		if (length > MAX) {
			return answer(413, 'too big');
		}
		const body = new Uint8Array(await request.arrayBuffer());
		if (body.length === 0 || body.length > MAX) {
			return answer(413, 'empty or too big');
		}
		const problem = checkZip(body);
		if (problem) {
			return answer(422, problem);
		}
		const tag = `code-${parts[4]}-${Math.floor(parseFloat(parts[1]))}_${Math.floor(parseFloat(parts[2]))}`;
		const release = await findOrMakeRelease(env, tag, parts[4]);
		if (!release) {
			return answer(502, 'the store did not answer');
		}
		const upload = await fetch(`https://uploads.github.com/repos/${env.REPO}/releases/${release.id}/assets?name=${encodeURIComponent(name + '.zip')}`, {
			method: 'POST',
			headers: { ...github(env), 'Content-Type': 'application/zip' },
			body,
		});
		if (upload.status === 201) {
			return answer(201, `kept: ${tag}/${name}.zip`);
		}
		if (upload.status === 422) {
			return answer(200, 'already shared');	// (an asset of that name is there: the first one stays)
		}
		return answer(502, `the store said ${upload.status}`);
	},
};

function answer(status, text) {
	return new Response(text + '\n', { status, headers: { 'Content-Type': 'text/plain' } });
}

function github(env) {
	return {
		Authorization: `Bearer ${env.GITHUB_TOKEN}`,
		Accept: 'application/vnd.github+json',
		'User-Agent': 'open-planet-relay',
		'X-GitHub-Api-Version': '2022-11-28',
	};
}

// The release for this road code and square: found, or made (two senders at once: the second finds the first's)
async function findOrMakeRelease(env, tag, code) {
	const api = `https://api.github.com/repos/${env.REPO}/releases`;
	let found = await fetch(`${api}/tags/${tag}`, { headers: github(env) });
	if (found.ok) {
		return found.json();
	}
	const made = await fetch(api, {
		method: 'POST',
		headers: { ...github(env), 'Content-Type': 'application/json' },
		body: JSON.stringify({
			tag_name: tag,
			name: tag,
			body: `Shared road work for road code ${code}, this 1-degree square. Made from OpenStreetMap data (ODbL) and open height data: see the README.`,
		}),
	});
	if (made.ok) {
		return made.json();
	}
	found = await fetch(`${api}/tags/${tag}`, { headers: github(env) });
	return found.ok ? found.json() : null;
}

// Only a real zip of road work: its directory read from the end, every entry one of the allowed names (no folders, no
// paths), a manifest and at least one road work file, none too big unpacked. The game checks each file's sha256 against
// the manifest again when it downloads, and the world's own fingerprints check that the work fits its map.
function checkZip(bytes) {
	const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	if (bytes.length < 22 || view.getUint32(0, true) !== 0x04034b50) {
		return 'not a zip';
	}
	let end = -1;
	for (let at = bytes.length - 22; at >= Math.max(0, bytes.length - 22 - 65535); --at) {
		if (view.getUint32(at, true) === 0x06054b50) {
			end = at;
			break;
		}
	}
	if (end < 0) {
		return 'no zip directory';
	}
	const count = view.getUint16(end + 10, true);
	let at = view.getUint32(end + 16, true);
	if (count < 2 || count > 8) {
		return 'wrong number of files';
	}
	let manifest = false;
	let work = 0;
	const decoder = new TextDecoder();
	for (let k = 0; k < count; ++k) {
		if (at + 46 > bytes.length || view.getUint32(at, true) !== 0x02014b50) {
			return 'broken zip directory';
		}
		const unpacked = view.getUint32(at + 24, true);
		const nameLength = view.getUint16(at + 28, true);
		const extra = view.getUint16(at + 30, true);
		const comment = view.getUint16(at + 32, true);
		if (at + 46 + nameLength > bytes.length) {
			return 'broken zip directory';
		}
		const name = decoder.decode(bytes.subarray(at + 46, at + 46 + nameLength));
		if (unpacked > MAX_FILE) {
			return `${name} too big`;
		}
		if (name === 'manifest.json') {
			manifest = true;
		} else if (FILE.test(name)) {
			work += 1;
		} else {
			return 'a file that is not road work';
		}
		at += 46 + nameLength + extra + comment;
	}
	return manifest && work > 0 ? '' : 'no manifest or no road work';
}
