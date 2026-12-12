// Apple's relay played by werift, for test_webrtc_e2e.py: solicits an offer from hk3tx the way
// hk3.so forwards it ('W' datagrams), answers it, connects (ICE, DTLS, SRTP), takes the video,
// opens each SFrame with its own JavaScript SFrame (RFC 9605 and Apple's per-stream key) and
// writes the access units as Annex B. Results go to WORK/peer-result.json.
//     node test_webrtc_peer.mjs BASE_PORT WORK_DIR WERIFT_DIR SECONDS
import { createRequire } from 'node:module';
import crypto from 'node:crypto';
import dgram from 'node:dgram';
import fs from 'node:fs';
import path from 'node:path';

const [base, work, weriftDir, seconds] = process.argv.slice(2);
const { RTCPeerConnection, RTCRtpCodecParameters, RtcpPayloadSpecificFeedback, PictureLossIndication, RtpHeader } =
  createRequire(path.join(weriftDir, 'peer.js'))('werift');

// ---- TLV8 ----
const item = (t, v) => {
  const parts = []; let o = 0;
  do { const c = v.subarray(o, o + 255); parts.push(Buffer.from([t, c.length]), c); o += 255; } while (o < v.length);
  return Buffer.concat(parts);
};
function parse(b) {
  const out = []; let i = 0, last;
  while (i + 2 <= b.length) {
    const t = b[i], l = b[i + 1], v = b.subarray(i + 2, i + 2 + l); i += 2 + l;
    if (t === 0 && l === 0) { last = undefined; continue; }
    if (last && last.t === t && last.l === 255) { last.v = Buffer.concat([last.v, v]); last.l = l; continue; }
    last = { t, v, l }; out.push(last);
  }
  return out;
}
const get = (items, t) => items.find((x) => x.t === t)?.v;

const sock = dgram.createSocket('udp4');
await new Promise((r) => sock.bind(0, '127.0.0.1', r));
function ask(kind, tlv) {
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error('hk3tx did not answer')), 3000);
    sock.once('message', (m) => { clearTimeout(timer); resolve(m); });
    sock.send(Buffer.concat([Buffer.from(['W'.charCodeAt(0), kind]), tlv]), Number(base), '127.0.0.1');
  });
}

// ---- SFrame, from RFC 9605 and the per-stream step ----
const hkdf = (ikm, salt, info, n) => Buffer.from(crypto.hkdfSync('sha512', ikm, salt, info, n));
function streamKeys(group, ssrc, kid, suite = 6) {
  const s = Buffer.alloc(4); s.writeUInt32BE(ssrc);
  const base = hkdf(group, s, Buffer.from('SFrame 1.0 RTP Stream'), 64);
  const suffix = Buffer.alloc(10); suffix.writeBigUInt64BE(kid); suffix.writeUInt16BE(suite, 8);
  const key = hkdf(base, Buffer.alloc(0), Buffer.concat([Buffer.from('SFrame 1.0 Secret key '), suffix]), 96);
  const salt = hkdf(base, Buffer.alloc(0), Buffer.concat([Buffer.from('SFrame 1.0 Secret salt '), suffix]), 12);
  return { enc: key.subarray(0, 32), auth: key.subarray(32), salt, nt: suite === 8 ? 4 : suite === 7 ? 8 : 10 };
}
function openFrame(keys, f) {
  const c = f[0]; let i = 1, kid = BigInt((c >> 4) & 7), ctr = BigInt(c & 7);
  if (c & 0x80) { kid = 0n; for (let k = 0; k <= ((c >> 4) & 7); k++) kid = (kid << 8n) | BigInt(f[i++]); }
  if (c & 0x08) { ctr = 0n; for (let k = 0; k <= (c & 7); k++) ctr = (ctr << 8n) | BigInt(f[i++]); }
  const nt = keys.nt, hdr = f.subarray(0, i), ct = f.subarray(i, f.length - nt), tag = f.subarray(f.length - nt);
  const cb = Buffer.alloc(12); cb.writeBigUInt64BE(ctr, 4);
  const nonce = Buffer.from(keys.salt.map((x, k) => x ^ cb[k]));
  const lens = Buffer.alloc(24); lens.writeBigUInt64BE(BigInt(hdr.length)); lens.writeBigUInt64BE(BigInt(ct.length), 8); lens.writeBigUInt64BE(BigInt(nt), 16);
  const mac = crypto.createHmac('sha512', keys.auth).update(lens).update(nonce).update(hdr).update(ct).digest().subarray(0, nt);
  if (!crypto.timingSafeEqual(mac, tag)) throw new Error('SFrame tag');
  const d = crypto.createDecipheriv('aes-256-ctr', keys.enc, Buffer.concat([nonce, Buffer.alloc(4)]));
  return { kid, ctr, pt: Buffer.concat([d.update(ct), d.final()]) };
}

// The sealing side, for the viewer's microphone: header (RFC 9605 4.3), AES-CTR, then the HMAC tag
function sealFrame(keys, kid, ctr, pt) {
  const big = (v) => { const b = []; do { b.unshift(Number(v & 0xffn)); v >>= 8n; } while (v > 0n); return b; };
  let c = 0; const extra = [];
  if (kid < 8n) c |= Number(kid) << 4; else { const k = big(kid); c |= 0x80 | ((k.length - 1) << 4); extra.push(...k); }
  if (ctr < 8n) c |= Number(ctr); else { const k = big(ctr); c |= 0x08 | (k.length - 1); extra.push(...k); }
  const hdr = Buffer.from([c, ...extra]);
  const cb = Buffer.alloc(12); cb.writeBigUInt64BE(ctr, 4);
  const nonce = Buffer.from(keys.salt.map((x, k) => x ^ cb[k]));
  const e = crypto.createCipheriv('aes-256-ctr', keys.enc, Buffer.concat([nonce, Buffer.alloc(4)]));
  const ct = Buffer.concat([e.update(pt), e.final()]);
  const lens = Buffer.alloc(24); lens.writeBigUInt64BE(BigInt(hdr.length)); lens.writeBigUInt64BE(BigInt(ct.length), 8); lens.writeBigUInt64BE(BigInt(keys.nt), 16);
  const tag = crypto.createHmac('sha512', keys.auth).update(lens).update(nonce).update(hdr).update(ct).digest().subarray(0, keys.nt);
  return Buffer.concat([hdr, ct, tag]);
}

const result = { states: [] };
const out = fs.openSync(path.join(work, 'got.h265'), 'w');
try {
  // A write for a session that does not exist
  result.unknownSession = parse(await ask(2, Buffer.concat([item(1, crypto.randomBytes(16)), item(2, Buffer.from('v=0'))])));
  result.unknownSessionStatus = get(result.unknownSession, 2)?.[0];
  delete result.unknownSession;

  const offerReply = parse(await ask(1, item(1, item(1, Buffer.from([1])))));
  const id = get(offerReply, 1), sdp = get(offerReply, 2)?.toString() ?? '';
  const sf = parse(get(offerReply, 5) ?? Buffer.alloc(0)), group = get(sf, 1), kidBytes = get(sf, 2);
  const tlvCandidates = offerReply.filter((x) => x.t === 3).map((x) => get(parse(x.v), 1)?.toString());
  result.offer = {
    status: get(offerReply, 4)?.[0], sessionBytes: id?.length, sdpBytes: sdp.length, groupKeyBytes: group?.length,
    kid: kidBytes ? Number(kidBytes.readBigUInt64LE()) : undefined, tlvCandidates: tlvCandidates.length,
    has: Object.fromEntries(['a=group:BUNDLE 0 1', 'a=setup:actpass', 'H265/90000', 'tx-mode=SRST', 'opus/48000/2', 'a=rid:1 send',
      'a=simulcast:send 1', 'b=AS:', 'b=TIAS:', 'rtp-stream-id', 'a=rtcp-mux', 'typ host', 'a=fingerprint:sha-256 ', 'a=extmap-allow-mixed', 'a=ice-options:trickle'].map((k) => [k, sdp.includes(k)])),
  };
  const fingerprint = /a=fingerprint:sha-256 ([0-9A-F:]+)/.exec(sdp)?.[1].replaceAll(':', '').toLowerCase();
  const ssrc = Number(/m=video[\s\S]*?a=ssrc:(\d+) cname/.exec(sdp)?.[1]);
  const assrc = Number(/m=audio[\s\S]*?a=ssrc:(\d+) cname/.exec(sdp)?.[1]);

  const pc = new RTCPeerConnection({
    iceServers: [{ urls: 'stun:127.0.0.1:9' }], iceUseIpv6: false, iceUseTcp: false, iceInterfaceAddresses: { udp4: '127.0.0.1' }, bundlePolicy: 'max-bundle',
    codecs: {
      video: [new RTCRtpCodecParameters({ mimeType: 'video/H265', clockRate: 90000, payloadType: 99 })],
      audio: [new RTCRtpCodecParameters({ mimeType: 'audio/opus', clockRate: 48000, payloadType: 110, channels: 2 })],
    },
  });
  pc.connectionStateChange.subscribe((s) => result.states.push(s));
  await pc.setRemoteDescription({ type: 'offer', sdp });
  await pc.setLocalDescription(await pc.createAnswer());
  if (pc.iceGatheringState !== 'complete') await new Promise((r) => pc.iceGatheringStateChange.subscribe((s) => s === 'complete' && r()));
  const answer = pc.localDescription.sdp;
  result.answerSetup = /a=setup:(\w+)/.exec(answer)?.[1];
  const candidates = [...answer.matchAll(/^a=(candidate:.*)$/gm)].map((m) => item(1, Buffer.from(m[1].trim())));
  const tlv = [item(1, id), item(2, Buffer.from(answer))];
  candidates.forEach((c, i) => tlv.push(...(i ? [Buffer.from([0, 0])] : []), item(3, c)));
  result.answerStatus = get(parse(await ask(2, Buffer.concat(tlv))), 2)?.[0];

  const keys = group && ssrc ? streamKeys(group, ssrc, 0x100n) : undefined;
  const akeys = group && assrc ? streamKeys(group, assrc, 0x100n, 8) : undefined;
  const audio = { packets: 0, opened: 0, silence: 0, sound: 0, runs: [], failures: 0, ssrcMatches: true, tsSteps: new Set() };
  const run = (kind) => { const r = audio.runs[audio.runs.length - 1]; if (r && r[0] === kind) r[1]++; else audio.runs.push([kind, 1]); };
  const soundOut = fs.openSync(path.join(work, 'sound-got.opus'), 'w');   // the camera's sound as it arrived, for sound_check
  audio.srOffsets = [];
  let lastAts; const rtcpTypes = {}, reportsOn = {};
  let ridPackets = 0;
  const video = { packets: 0, frames: 0, keyFirst: undefined, failures: 0, seqGaps: 0, ctrs: [], tsBackwards: 0, aud: 0, paramSetsFirst: false, ssrcs: new Set(),
    arrivals: [], stamps: [], pliAt: undefined };
  let chunks = [], lastSeq, lastTs;
  for (const t of pc.dtlsTransports) {
    t.onRtcp.subscribe((r) => {
      rtcpTypes[r.type] = (rtcpTypes[r.type] ?? 0) + 1;
      if (r.type === 200 && r.ssrc === assrc && lastAts !== undefined)
        audio.srOffsets.push((r.senderInfo.rtpTimestamp - lastAts) | 0);
      if (r.type === 200 || r.type === 201) for (const b of r.reports ?? []) reportsOn[b.ssrc] = { highest: b.highestSequence, lost: b.packetsLost, type: r.type, from: r.ssrc };
    });
    t.onRtp.subscribe((p) => {
      if (p.header.payloadType === 110) {
        audio.packets++;
        if (p.header.ssrc !== assrc) audio.ssrcMatches = false;
        if (lastAts !== undefined) audio.tsSteps.add((p.header.timestamp - lastAts) >>> 0);
        lastAts = p.header.timestamp;
        try {
          if (p.payload[0] !== 0xc0) throw new Error('descriptor');
          const { pt } = openFrame(akeys, p.payload.subarray(1));
          audio.opened++;
          if (pt.equals(Buffer.from([0xf8, 0xff, 0xfe]))) { audio.silence++; run('silence'); }
          else {
            audio.sound++; run('sound');
            fs.writeSync(soundOut, Buffer.concat([Buffer.from([pt.length >> 8, pt.length & 0xff]), pt]));
          }
        } catch { audio.failures++; }
        return;
      }
      if (p.header.payloadType !== 99) return;
      if ((p.header.extensions ?? []).some((e) => e.id === 1 && Buffer.from(e.payload).toString() === '1')) ridPackets++;
      video.packets++; video.ssrcs.add(p.header.ssrc);
      if (lastSeq !== undefined && p.header.sequenceNumber !== ((lastSeq + 1) & 0xffff)) video.seqGaps++;
      lastSeq = p.header.sequenceNumber;
      const d = p.payload[0];
      if (d & 0x80) chunks = [];
      chunks.push(p.payload.subarray(1));
      if (!(d & 0x40)) return;
      if (lastTs !== undefined && ((p.header.timestamp - lastTs) | 0) <= 0) video.tsBackwards++;
      lastTs = p.header.timestamp;
      video.arrivals.push(Date.now()); video.stamps.push(p.header.timestamp);
      try {
        const { kid, ctr, pt } = openFrame(keys, Buffer.concat(chunks));
        if (kid !== 0x100n) throw new Error('kid');
        video.ctrs.push(Number(ctr));
        const types = [];
        for (let i = 0; i + 4 <= pt.length; ) {
          const n = pt.readUInt32BE(i), nal = pt.subarray(i + 4, i + 4 + n); i += 4 + n;
          types.push((nal[0] >> 1) & 0x3f);
          fs.writeSync(out, Buffer.concat([Buffer.from([0, 0, 0, 1]), nal]));
        }
        if (!video.frames) { video.keyFirst = types.some((x) => x >= 16 && x <= 21); video.paramSetsFirst = [32, 33, 34].every((x) => types.includes(x)); }
        video.aud += types.filter((x) => x === 35).length;
        video.frames++;
        if (video.frames === 1) fs.writeFileSync(path.join(work, 'sound-start'), '');   // the camera's sound begins now (ring_feeder --wait-for)
      } catch { video.failures++; }
      chunks = [];
    });
  }
  // A key-frame request from the viewer, as Apple's relay sends them: frames must keep coming
  setTimeout(() => {
    video.pliAt = Date.now();
    for (const t of pc.dtlsTransports)
      t.sendRtcp([new RtcpPayloadSpecificFeedback({ feedback: new PictureLossIndication({ senderSsrc: 1, mediaSsrc: ssrc }) })]).catch(() => {});
  }, 3000);
  // The hub's renegotiation, as logged on 3 December: a third section for the viewer's microphone,
  // naming its stream and that stream's retransmissions. Our answer is only inspected: werift does not change.
  await new Promise((r) => setTimeout(r, 2000));
  const relay = ['v=0', 'o=rtc 1 0 IN IP4 127.0.0.1', 's=-', 't=0 0', 'a=group:BUNDLE 0 1 talk-mid', 'a=group:LS 0 1 talk-mid',
    'a=msid-semantic:WMS *', 'a=ice-lite',
    'm=video 9 UDP/TLS/RTP/SAVPF 99', 'c=IN IP4 127.0.0.1', 'a=mid:0', 'a=extmap:1 urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id', 'a=recvonly',
    'a=rtcp-rsize', 'a=rid:1 recv', 'a=simulcast:recv 1', 'a=rtcp-mux', 'a=rtpmap:99 H265/90000', 'a=rtcp-fb:99 nack', 'a=rtcp-fb:99 nack pli',
    'a=rtcp-fb:99 ccm fir', 'a=fmtp:99 profile-id=1;tier-flag=0;level-id=153;tx-mode=SRST', 'a=setup:active', 'a=ice-ufrag:x', 'a=ice-pwd:yyyyyyyyyyyyyyyyyyyyyy',
    'm=audio 9 UDP/TLS/RTP/SAVPF 110', 'c=IN IP4 127.0.0.1', 'a=mid:1', 'a=recvonly', 'a=rtcp-mux', 'a=rtpmap:110 opus/48000/2',
    'a=fmtp:110 minptime=20;useinbandfec=1;stereo=0;sprop-stereo=0', 'a=setup:active',
    'm=audio 9 UDP/TLS/RTP/SAVPF 110', 'c=IN IP4 127.0.0.1', 'a=mid:talk-mid', 'a=sendonly', 'a=rtcp-rsize', 'a=sframe',
    'a=ssrc-group:FID 1592590337 1592590591', 'a=ssrc:1592590337 cname:', 'a=ssrc:1592590591 cname:', 'a=rtcp-mux', 'a=rtpmap:110 opus/16000/1',
    'a=fmtp:110 minptime=20;useinbandfec=0', 'a=setup:active', ''].join('\r\n');
  const ra = parse(await ask(4, Buffer.concat([item(1, id), item(2, Buffer.from(relay))])));
  const rsdp = get(ra, 2)?.toString() ?? '';
  const secs = rsdp.split(/\r\nm=/).slice(1);
  result.relayReoffer = {
    status: get(ra, 3)?.[0], sections: secs.length,
    mids: secs.map((x) => /a=mid:(\S+)/.exec(x)?.[1]), dirs: secs.map((x) => /a=(sendonly|recvonly|inactive|sendrecv)/.exec(x)?.[1]),
    passive: secs.every((x) => x.includes('a=setup:passive')), bundle: rsdp.includes('a=group:BUNDLE 0 1 talk-mid'),
    talkCodec: secs[2]?.includes('a=rtpmap:110 opus/16000/1'), ridSend: secs[0]?.includes('a=rid:1 send') && secs[0]?.includes('a=simulcast:send 1'),
    sameIce: rsdp.includes('a=ice-ufrag:' + /a=ice-ufrag:(\S+)/.exec(sdp)?.[1]),
    origin: Number(/^o=\S+ \S+ (\d+)/m.exec(rsdp)?.[1]),
    micSsrc: Number(/a=ssrc:(\d+) cname:hk3/.exec(secs[2] ?? '')?.[1]),
  };
  // A real renegotiation from werift: it adds a microphone track and applies our answer, mid-stream
  try {
    pc.addTransceiver('audio', { direction: 'sendonly' });
    await pc.setLocalDescription(await pc.createOffer());
    const wa = parse(await ask(4, Buffer.concat([item(1, id), item(2, Buffer.from(pc.localDescription.sdp))])));
    result.weriftReofferStatus = get(wa, 3)?.[0];
    result.weriftReofferOrigin = Number(/^o=\S+ \S+ (\d+)/m.exec(get(wa, 2)?.toString() ?? '')?.[1]);
    await pc.setRemoteDescription({ type: 'answer', sdp: get(wa, 2)?.toString() ?? '' });
    result.weriftReofferApplied = true;
    result.framesAtReoffer = video.frames;
  } catch (e) { result.weriftReofferError = String(e?.message ?? e); }
  // Talk, as the hub sends it: the viewer's key in Update Session, then two microphone streams on
  // payload type 119, the voice the reoffer named and a second one with bigger packets that it did
  // not, 48 kHz timestamps, each Opus packet sealed with suite 0x0008 under its SSRC's key behind one
  // descriptor byte. Three voice packets come before the key, two are lost, and then the key is removed.
  const talk = { voiceSsrc: 0x5eed0001, copySsrc: 0x5eed0002, voiceSent: 0, afterRemoval: 0 };
  try {
    const packets = (f) => { const d = fs.readFileSync(path.join(work, f)), out = []; for (let i = 0; i < d.length; ) { const l = d.readUInt16BE(i); out.push(d.subarray(i + 2, i + 2 + l)); i += 2 + l; } return out; };
    const voice = packets('voice.opus'), copy = packets('copy.opus');
    const tkey = crypto.randomBytes(32), tkid = 0x2an, kidLE = Buffer.alloc(8); kidLE.writeBigUInt64LE(tkid);
    const vk = streamKeys(tkey, talk.voiceSsrc, tkid, 8), ck = streamKeys(tkey, talk.copySsrc, tkid, 8);
    const t = pc.dtlsTransports[0];
    let vseq = 65530, cseq = 1000, vctr = 0n, cctr = 0n;
    const send = (ssrc, seq, ts, keys, ctr, opus) => t.sendRtp(Buffer.concat([Buffer.from([0xc0]), sealFrame(keys, tkid, ctr, opus)]),
      new RtpHeader({ payloadType: 119, sequenceNumber: seq & 0xffff, timestamp: ts >>> 0, ssrc, marker: false }));
    const began = Date.now();                                  // a phone's clock: each packet at its own time, however long the last took
    for (let i = 0; i < voice.length + 10; i++) {
      if (i === 3 || i === 30) talk.addStatus = get(parse(await ask(5, Buffer.concat([item(1, id), item(2, Buffer.concat([item(1, tkey), item(2, kidLE)]))]))), 2)?.[0];
      if (i === voice.length) talk.removeStatus = get(parse(await ask(5, Buffer.concat([item(1, id), item(3, item(1, kidLE))]))), 2)?.[0];
      const ts = 7000 + i * 960;
      if (i !== 100 && i !== 101) { await send(talk.voiceSsrc, vseq, ts, vk, vctr, voice[i % voice.length]); talk.voiceSent++; if (i >= voice.length) talk.afterRemoval++; }
      if (i === 30) { await send(talk.voiceSsrc, ++vseq, ts, vk, vctr - 1n, voice[i - 1]); talk.voiceSent++; }
      vseq++; vctr++;
      await send(talk.copySsrc, cseq++, ts, ck, cctr++, copy[i % copy.length]);
      await new Promise((r) => setTimeout(r, Math.max(0, began + (i + 1) * 20 - Date.now())));
    }
    // The copy stream ends with a BYE naming only it: Talk carries on, the session stays
    const bye = Buffer.alloc(8); bye[0] = 0x81; bye[1] = 203; bye.writeUInt16BE(1, 2); bye.writeUInt32BE(talk.copySsrc, 4);
    await t.sendRtcp([{ serialize: () => bye }]);
    talk.framesAtBye = video.frames;
  } catch (e) { talk.error = String(e?.stack ?? e); }
  await new Promise((r) => setTimeout(r, 1500));               // a sender report or two with the reception reports
  talk.framesAfterBye = video.frames - (talk.framesAtBye ?? video.frames);
  talk.reportOnVoice = reportsOn[talk.voiceSsrc]; talk.reportOnCopy = reportsOn[talk.copySsrc];
  result.talk = talk;
  await new Promise((r) => setTimeout(r, Number(seconds) * 1000 - 2000));
  result.framesAfterReoffer = video.frames - (result.framesAtReoffer ?? video.frames);
  result.authenticatedCamera = pc.dtlsTransports.every((t) => t.dtls?.remoteCertificate &&
    crypto.createHash('sha256').update(t.dtls.remoteCertificate).digest('hex') === fingerprint);
  result.endStatus = get(parse(await ask(3, Buffer.concat([item(1, id), item(2, Buffer.from([1]))]))), 2)?.[0];
  result.afterEndStatus = get(parse(await ask(3, Buffer.concat([item(1, id), item(2, Buffer.from([1]))]))), 2)?.[0];
  const pending = get(parse(await ask(1, item(1, item(1, Buffer.from([1]))))), 1);
  const routes = Buffer.alloc(20); routes.writeUInt32LE(1, 12); routes.writeUInt32LE(3, 16);
  const routeFile = path.join(work, 'routes');
  fs.writeFileSync(routeFile + '.new', routes); fs.renameSync(routeFile + '.new', routeFile);
  await new Promise((r) => setTimeout(r, 200));
  routes.writeUInt32LE(7, 16);
  fs.writeFileSync(routeFile + '.new', routes); fs.renameSync(routeFile + '.new', routeFile);
  result.pendingAfterSwitch = get(parse(await ask(3, Buffer.concat([item(1, pending), item(2, Buffer.from([1]))]))), 2)?.[0];
  video.ctrSequential = video.ctrs.every((c, i) => i === 0 || c === video.ctrs[i - 1] + 1);
  const after = video.arrivals.filter((t) => video.pliAt && t > video.pliAt);
  video.framesInSecondAfterPli = after.filter((t) => t <= video.pliAt + 1000).length;
  video.longestGapMsAfterFirst = video.arrivals.slice(1).reduce((m, t, i) => Math.max(m, t - video.arrivals[i]), 0);
  // live frames only: the second half, after any catch-up from a replayed key frame
  const live = video.stamps.slice(video.stamps.length >> 1);
  const deltas = live.slice(1).map((t, i) => (t - live[i]) >>> 0).sort((a, b) => a - b);
  video.medianTsDelta = deltas[deltas.length >> 1];
  video.tsDeltasNearMedian = deltas.filter((d) => Math.abs(d - video.medianTsDelta) <= 2700).length / Math.max(1, deltas.length);
  delete video.arrivals; delete video.stamps;
  video.ssrcMatches = video.ssrcs.size === 1 && video.ssrcs.has(ssrc);
  delete video.ctrs; delete video.ssrcs;
  result.video = video;
  audio.tsSteps = [...audio.tsSteps].slice(0, 5);
  result.audio = audio; result.rtcpTypes = rtcpTypes; result.ridPackets = ridPackets; result.videoPackets = video.packets;
  await pc.close();
} catch (e) {
  result.error = String(e?.stack ?? e);
} finally {
  fs.closeSync(out);
  fs.writeFileSync(path.join(work, 'peer-result.json'), JSON.stringify(result, null, 2) + '\n');
  sock.close();
  setTimeout(() => process.exit(0), 200);
}
