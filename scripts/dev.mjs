import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import {
    copyFileSync, lstatSync, mkdtempSync, readFileSync, readdirSync, rmSync,
    writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';

const npm_inputs = ['package.json', 'package-lock.json'];
const xmake_inputs = ['xmake.lua', 'xmake-requires.lock'];
const inputs = [
    ...npm_inputs, ...xmake_inputs, '.clang-format', '.env', 'config.json',
    'docs', 'migrations', 'public', 'scripts/build_docs.mjs', 'src', 'tests', 'views',
];
const generated = new Set(['public/demo.css', 'public/uploads']);
const npm_stamp = 'node_modules/.dev-manifests';
const arch = { arm64: 'arm64', x64: 'x86_64' }[process.arch];
if (!arch) throw new Error(`Unsupported development architecture: ${process.arch}`);

const binaries = mkdtempSync(join(tmpdir(), 'drakoforge-dev-'));
const children = new Set();
let stopping = false;
let configured;
let server;
let build_number = 0;

function fingerprint(paths, contents = false) {
    const hash = createHash('sha256');
    function scan(path) {
        if (generated.has(path)) return;
        try {
            const stat = lstatSync(path);
            if (stat.isDirectory()) {
                for (const name of readdirSync(path).sort()) scan(join(path, name));
            } else if (stat.isFile()) {
                if (contents) {
                    hash.update(JSON.stringify(path));
                    hash.update(readFileSync(path));
                } else {
                    hash.update(JSON.stringify([path, stat.size, stat.mtimeMs, stat.ctimeMs, stat.ino]));
                }
            }
        } catch (error) {
            if (error.code !== 'ENOENT') throw error;
        }
    }
    for (const path of paths) scan(path);
    return hash.digest('hex');
}

function launch(program, args = []) {
    const child = spawn(program, args, { detached: true, stdio: 'inherit' });
    const task = { child };
    children.add(task);
    task.done = new Promise((resolve) => {
        child.once('error', (error) => resolve(error.message));
        child.once('close', (code, signal) => resolve(signal ?? code));
    }).then((result) => {
        children.delete(task);
        return result;
    });
    return task;
}

function signal_group({ child }, signal) {
    if (!child.pid) return;
    try {
        process.kill(-child.pid, signal);
    } catch (error) {
        if (error.code !== 'ESRCH') throw error;
    }
}

function stop(task) {
    if (task.stopped || !children.has(task)) return task.done;
    signal_group(task, 'SIGTERM');
    const timeout = setTimeout(() => signal_group(task, 'SIGKILL'), 8000);
    task.stopped = task.done.finally(() => clearTimeout(timeout));
    return task.stopped;
}

async function run(program, args) {
    if (stopping) throw new Error('Stopping');
    const result = await launch(program, args).done;
    if (result !== 0) throw new Error(`${program} ${args.join(' ')} exited with ${result}`);
}

function cached_npm_stamp() {
    try {
        return readFileSync(npm_stamp, 'utf8');
    } catch (error) {
        if (error.code !== 'ENOENT') throw error;
    }
}

async function rebuild() {
    const npm_version = `${process.version}:${process.arch}:${fingerprint(npm_inputs, true)}`;
    if (cached_npm_stamp() !== npm_version) {
        await run('npm', ['ci', '--no-audit', '--no-fund']);
        writeFileSync(npm_stamp, npm_version);
    }

    const config = fingerprint(xmake_inputs, true);
    if (configured !== config) {
        await run('xmake', [
            'f', '-y', '-m', 'debug', '--toolchain=gcc',
            `--postgresql=${process.env.DRAKOFORGE_DEV_POSTGRESQL ?? 'n'}`,
        ]);
        configured = config;
    }

    await run('npm', ['run', 'build:css']);
    await run('xmake', ['build', '-j2', 'app_server']);
    await run('xmake', ['build', '-j2', 'drakoforge']);
    if (stopping) return;

    if (server) await stop(server);
    if (stopping) return;

    await run(`build/linux/${arch}/debug/drakoforge`, ['schema', 'apply']);
    if (stopping) return;

    const binary = join(binaries, `app_server-${++build_number}`);
    copyFileSync(`build/linux/${arch}/debug/app_server`, binary);
    const current = launch(binary);
    server = current;
    void current.done.then((result) => {
        rmSync(binary, { force: true });
        if (server === current && !stopping) {
            server = undefined;
            if (result !== 0 && result !== 'SIGTERM') {
                console.error(`Dev server exited with ${result}. Waiting for an edit.`);
            }
        }
    });
}

function shutdown() {
    stopping = true;
    for (const task of children) void stop(task);
}

process.on('SIGINT', shutdown);
process.on('SIGTERM', shutdown);

try {
    let last_attempt;
    while (!stopping) {
        const current = fingerprint(inputs);
        if (current !== last_attempt) {
            await delay(250);
            if (stopping) break;
            if (current === fingerprint(inputs)) {
                last_attempt = current;
                console.log('Building development app');
                try {
                    await rebuild();
                } catch (error) {
                    if (!stopping) console.error(`${error.message}. Waiting for an edit.`);
                }
            }
        }
        if (!stopping) await delay(400);
    }
} finally {
    await Promise.all([...children].map(stop));
    rmSync(binaries, { recursive: true, force: true });
}
