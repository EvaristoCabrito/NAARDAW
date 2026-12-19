#!/usr/bin/env python3
"""Desvio entre flash e bip num arquivo exportado (seção 15 da especificação).

Uso: check_sync.py <arquivo> [--gen naar-gen-media.exe] [--min-pares 3]
                   [--tolerancia 0]

O arquivo de teste (naar-gen-media video/sincronia) tem tela preta com um
quadro branco a cada segundo e, no início exato desse quadro, um bip de 1 kHz
e 10 ms (seno começando em fase zero, amplitude 0,5). O naar-gen-media
decodifica o arquivo (analisar): brilho de cada quadro com o instante dele e
o áudio em mono (--leitor mf: pelo Media Foundation, como o player do
Windows). Aqui:

- flash: quadro com brilho acima de 0,5 depois de um quadro escuro;
- bip: começo achado pela correlação com o bip original perto do primeiro
  trecho acima do limiar (exato também depois de AAC);
- desvio = começo do bip - instante do flash, em amostras e em quadros.

Sai com 0 se houver pelo menos --min-pares pares e todo desvio, arredondado
para a amostra, ficar a no máximo --tolerancia amostras de --esperado
(padrão 0); senão, 1.
"""

import argparse
import array
import json
import math
import os
import subprocess
import sys
import tempfile


def default_gen():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    for config in ("Release", "Debug"):
        exe = os.path.join(root, "build", "msvc", "tools", config, "naar-gen-media.exe")
        if os.path.exists(exe):
            return exe
    return None


def load(prefix):
    with open(prefix + "_info.json", encoding="utf-8") as f:
        info = json.load(f)
    frames = []
    with open(prefix + "_video.csv", encoding="utf-8") as f:
        next(f)
        for line in f:
            t, luma = line.strip().split(",")
            frames.append((float(t), float(luma)))
    audio = array.array("f")
    with open(prefix + "_audio.f32", "rb") as f:
        audio.frombytes(f.read())
    return info, frames, audio


def flashes(frames):
    out = []
    previous = 0.0
    for t, luma in frames:
        if luma > 0.5 and previous <= 0.5:
            out.append(t)
        previous = luma
    return out


def beeps(audio, rate):
    """Começo de cada bip, em amostras desde a primeira amostra do áudio."""
    length = rate // 100
    template = [0.5 * math.sin(2.0 * math.pi * 1000.0 * n / rate) for n in range(length)]
    threshold = 0.05
    gap = rate // 5
    out = []
    i = 0
    n = len(audio)
    while i < n:
        if abs(audio[i]) < threshold:
            i += 1
            continue
        coarse = i
        best_lag = coarse
        best = -1e30
        search = rate // 400  # ±2,5 ms
        for lag in range(max(0, coarse - search), min(n - length, coarse + search) + 1):
            s = 0.0
            for k in range(0, length):
                s += audio[lag + k] * template[k]
            if s > best:
                best = s
                best_lag = lag
        out.append(best_lag)
        i = coarse + gap
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("arquivo")
    parser.add_argument("--gen", default=default_gen())
    parser.add_argument("--min-pares", type=int, default=3)
    parser.add_argument("--tolerancia", type=int, default=0)
    parser.add_argument("--esperado", type=int, default=0,
                        help="desvio esperado em amostras (ex.: 1024, o atraso do AAC "
                             "num leitor que ignora a lista de edição do MP4)")
    parser.add_argument("--leitor", choices=("ffmpeg", "mf"), default="ffmpeg",
                        help="mf: decodifica pelo Media Foundation (o player do Windows)")
    args = parser.parse_args()
    if not args.gen or not os.path.exists(args.gen):
        print("naar-gen-media.exe não encontrado (--gen)")
        return 2
    with tempfile.TemporaryDirectory(prefix="naar-sync-") as tmp:
        prefix = os.path.join(tmp, "analise")
        command = "analisar" if args.leitor == "ffmpeg" else "abrir-mf"
        rc = subprocess.run([args.gen, command, args.arquivo, prefix],
                            stdout=subprocess.DEVNULL).returncode
        if rc != 0:
            print(f"naar-gen-media {command} terminou com {rc}")
            return 2
        info, frames, audio = load(prefix)
    rate = info["sample_rate"]
    fps = info["fps_num"] / info["fps_den"] if info["fps_den"] else 0.0
    if rate <= 0 or fps <= 0.0:
        print("o arquivo precisa de vídeo e áudio")
        return 2
    start = info["audio_start"]
    found = [start + b / rate for b in beeps(audio, rate)]
    worst = 0
    pairs = 0
    print(f"{os.path.basename(args.arquivo)}: {len(frames)} quadros a {fps:.3f} qps, "
          f"áudio a {rate} Hz")
    print("   flash (s)    desvio (amostras)   desvio (quadros)")
    for t in flashes(frames):
        near = [b for b in found if abs(b - t) < 0.5]
        if not near:
            print(f"  {t:10.4f}    sem bip")
            worst = max(worst, 10**9)
            continue
        b = min(near, key=lambda x: abs(x - t))
        deviation = (b - t) * rate
        samples = round(deviation)
        frames_off = deviation * fps / rate
        print(f"  {t:10.4f}    {samples:+8d} ({deviation:+.2f})   {frames_off:+.4f}")
        worst = max(worst, abs(samples - args.esperado))
        pairs += 1
    ok = pairs >= args.min_pares and worst <= args.tolerancia
    expected = f" além das {args.esperado} esperadas" if args.esperado else ""
    print(f"{pairs} pares, maior desvio {worst} amostra(s){expected}: "
          f"{'OK' if ok else 'FALHOU'}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
