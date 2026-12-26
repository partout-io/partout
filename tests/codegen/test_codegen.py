#!/usr/bin/env python3
"""Byte parity, repeatability, schema sensitivity and failure safety (stdlib only)."""
from pathlib import Path
import hashlib
import json
import os
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
MODELS = {
    'swift': ROOT / 'runtimes/apple/Sources/PartoutCore/OpenAPI/Codegen',
    'kotlin': ROOT / 'runtimes/android/src/io/partout/models',
    'cpp': ROOT / 'runtimes/cpp',
}


def snapshot(directory):
    return {p.relative_to(directory).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in sorted(directory.rglob('*')) if p.is_file()}


def run(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def main():
    run('zig', 'test', str(ROOT / 'tools/openapi_schema.zig'), cwd=ROOT)
    golden = json.loads(Path(__file__).with_name('golden.json').read_text())
    schema = (ROOT / 'scripts/openapi.yaml').read_text()
    with tempfile.TemporaryDirectory(prefix='partout-codegen-test-') as tmp:
        tmp = Path(tmp)
        binary = tmp / 'codegen'
        run('zig', 'build-exe', str(ROOT / 'tools/openapi_codegen.zig'),
            '-O', 'ReleaseSafe', '-femit-bin=' + str(binary), cwd=tmp)
        schema_file = tmp / 'schema.yaml'
        schema_file.write_text(schema)
        excludes_block = (ROOT / 'build.zig').read_text().split('const default_api_excluded_schemas =', 1)[1].split(';', 1)[0]
        excludes = ''.join(re.findall(r'"([^"\n]*)"', excludes_block))
        zig_output = tmp / 'api_generated.zig'
        run(str(binary), str(schema_file), str(zig_output), '--exclude', excludes, cwd=tmp)
        assert zig_output.read_bytes() == (ROOT / 'src/core/api_generated.zig').read_bytes(), 'Zig model regression'
        print('Zig: existing output unchanged', flush=True)
        for language, models in MODELS.items():
            first, second = tmp / language, tmp / (language + '-repeat')
            run(str(binary), str(schema_file), str(first), '--language', language, cwd=tmp)
            # A different working directory, locale, timezone and output path must not matter.
            run(str(binary), str(schema_file), str(second), '--language', language,
                cwd=ROOT, env={**os.environ, 'TZ': 'Pacific/Honolulu', 'LC_ALL': 'C'})
            if language == 'kotlin':
                for source in first.glob('*.kt'):
                    assert '#include' not in source.read_text(), source
            if language == 'cpp':
                for source in first.rglob('*'):
                    if source.suffix not in ('.h', '.cc'):
                        continue
                    includes = [line for line in source.read_text().splitlines() if line.startswith('#include ')]
                    assert all('"' not in line for line in includes), source
                    if source.suffix == '.h' and source.name != 'Helpers.h':
                        assert includes[0] == '#include <partout/models/Helpers.h>', source
                        assert includes.count('#include <partout/models/Helpers.h>') == 1, source
                        assert '#include <partout/shared/Json.h>' not in includes, source
                        assert '#include <partout/shared/Export.h>' not in includes, source
            actual = snapshot(first)
            assert actual == snapshot(second), f'{language}: nondeterministic output'
            expected = snapshot(models)
            if language == 'cpp':
                expected = {name: digest for name, digest in expected.items()
                            if name.startswith(('models/', 'include/partout/models/'))}
            assert actual == expected, f'{language}: checked-in model drift'
            assert actual == golden[language], f'{language}: golden compatibility drift'
            print(f'{language}: {len(actual)} files match byte for byte', flush=True)

            # Adding a property must affect schema-derived output, never replay a snapshot.
            changed = schema.replace(
                '      properties:\n', '      properties:\n        regressionProbe:\n          type: boolean\n', 1)
            schema_file.write_text(changed)
            mutated = tmp / (language + '-mutated')
            run(str(binary), str(schema_file), str(mutated), '--language', language, cwd=tmp)
            extension = {'swift': 'swift', 'kotlin': 'kt', 'cpp': 'h'}[language]
            assert 'regressionProbe' in (mutated / ('include/partout/models/ABIEnvelope.h' if language == 'cpp' else 'ABIEnvelope.' + extension)).read_text()
            assert snapshot(mutated) != actual
            manifest = tmp / 'golden.json'
            manifest.write_text(json.dumps(golden), encoding='utf-8')
            run(str(binary), str(schema_file), str(mutated), '--language', language,
                '--update-golden', str(manifest), cwd=tmp)
            updated = json.loads(manifest.read_text())
            assert updated[language] == snapshot(mutated), 'golden does not hash rendered output'
            for other in MODELS:
                if other != language:
                    assert updated[other] == golden[other], 'unselected golden changed'
            before = manifest.read_bytes()
            assert b'\r' not in before and before.endswith(b'\n')
            run(str(binary), str(schema_file), str(mutated), '--language', language,
                '--update-golden', str(manifest), cwd=tmp)
            assert manifest.read_bytes() == before, 'golden update is not repeatable'
            schema_file.write_text(schema)

            # Reordering schema declarations must not change files or their contents.
            prefix, body = schema.split('  schemas:\n', 1)
            body, suffix = body.split('\ninfo:', 1)
            blocks = re.split(r'(?=^    [^ ].*:\n)', body, flags=re.M)
            reordered = prefix + '  schemas:\n' + ''.join(b.rstrip('\n') + '\n' for b in reversed(blocks) if b) + '\ninfo:' + suffix
            schema_file.write_text(reordered)
            shuffled = tmp / (language + '-shuffled')
            run(str(binary), str(schema_file), str(shuffled), '--language', language, cwd=tmp)
            assert snapshot(shuffled) == actual, f'{language}: declaration order leaked into output'
            schema_file.write_text(schema)

        for invalid in (
            schema.replace('          type: boolean', '          type: imaginary', 1),
            schema.replace('          type: boolean', '          type: boolean\n          nullable: true', 1),
            schema.replace('#/components/schemas/PartoutErrorCode', '#/components/schemas/Missing', 1),
            schema.replace('    ABIEnvelope:', '    ../ABIEnvelope:', 1),
            schema.replace('          type: boolean', '          type: boolean\n          type: string', 1),
            schema.replace('          type: boolean', '          type: boolean\n            minimum: 0', 1),
            schema.replace('      additionalProperties: false', '      additionalProperties: true', 1),
            schema.replace('      description: A hostname or IP address.', '      description: |\n        unsupported block scalar', 1),
        ):
            schema_file.write_text(invalid)
            for language in MODELS:
                target = tmp / language
                before = snapshot(target)
                failed = subprocess.run([str(binary), str(schema_file), str(target), '--language', language],
                                        cwd=tmp, capture_output=True)
                assert failed.returncode != 0, f'{language}: invalid schema accepted'
                assert snapshot(target) == before, f'{language}: invalid schema changed output'
        schema_file.write_text(schema)

        # Exercise the public wrapper, including Kotlin's historical directory layout.
        for language in MODELS:
            target = tmp / ('wrapper-' + language)
            package = 'Partout.Models' if language == 'cpp' else 'io.partout.models'
            command = [str(ROOT / 'scripts/gen-models.sh'), str(schema_file), language, str(target), package]
            run(*command, cwd=tmp)
            models = target / 'src/main/kotlin/io/partout/models' if language == 'kotlin' else target
            assert snapshot(models) == golden[language]
            (models / ('models/stale-file' if language == 'cpp' else 'stale-file')).write_text('stale')
            run(*command, cwd=tmp)
            assert snapshot(models) == golden[language], 'stale generated file survived'
            manifest = tmp / 'wrapper-golden.json'
            baseline = {key: {'stale-file': 'old-hash'} for key in MODELS}
            manifest.write_text(json.dumps(baseline), encoding='utf-8')
            run(*command, cwd=tmp)
            assert json.loads(manifest.read_text()) == baseline, 'implicit golden update'
            command += ['--update-golden', str(manifest)]
            run(*command, cwd=tmp)
            baseline[language] = golden[language]
            assert json.loads(manifest.read_text()) == baseline, 'wrapper golden update differs'
            before = manifest.read_bytes()
            schema_file.write_text(schema.replace('          type: boolean', '          type: imaginary', 1))
            failed = subprocess.run(command, cwd=tmp, capture_output=True)
            assert failed.returncode != 0
            assert snapshot(models) == golden[language], 'wrapper lost last good models'
            assert manifest.read_bytes() == before, 'failed wrapper changed golden'
            schema_file.write_text(schema)
            manifest.write_text('invalid JSON', encoding='utf-8')
            failed = subprocess.run(command, cwd=tmp, capture_output=True)
            assert failed.returncode != 0
            assert manifest.read_text() == 'invalid JSON'
            assert snapshot(models) == golden[language], 'invalid manifest changed models'
    print('Parity, repeatability, schema sensitivity and failure safety passed.', flush=True)


if __name__ == '__main__':
    main()
