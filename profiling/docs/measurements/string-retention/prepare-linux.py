import pathlib,hashlib,json,subprocess,sys
root=pathlib.Path(sys.argv[1]);source=root/'source';decoder=root/'decoder';source.mkdir();decoder.mkdir()
archive=pathlib.Path('/tmp/libdd-c-extraction.4gY987/build/_deps/ddc_test_zstd-subbuild/ddc_test_zstd-populate-prefix/src/zstd-1.5.7.tar.gz')
assert hashlib.sha256(archive.read_bytes()).hexdigest()=='eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3'
subprocess.run(['tar','-xzf',str(archive),'--strip-components=1','-C',str(decoder)],check=True)
subprocess.run(['tar','-xzf',str(root/'candidate.tar.gz'),'-C',str(source)],check=True)
manifest=json.loads((root/'snapshot.json').read_text())
for name,digest in manifest['files'].items():assert hashlib.sha256((source/name).read_bytes()).hexdigest()==digest,name
print('Verified',len(manifest['files']),'source files and pinned offline decoder',flush=True)
sys.exit(subprocess.run(['python3',str(root/'run_essential_sanitizers.py'),str(root),manifest['source_commit']]).returncode)
