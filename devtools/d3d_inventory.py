import collections, json, os, re, sys
root = sys.argv[1]
DEV = '''CreateBuffer CreateTexture1D CreateTexture2D CreateTexture3D CreateShaderResourceView CreateUnorderedAccessView CreateRenderTargetView
CreateDepthStencilView CreateInputLayout CreateVertexShader CreateGeometryShader CreatePixelShader CreateHullShader CreateDomainShader
CreateComputeShader CreateBlendState CreateDepthStencilState CreateRasterizerState CreateSamplerState CreateQuery CreatePredicate
CreateDeferredContext CheckFormatSupport CheckMultisampleQualityLevels CheckFeatureSupport GetImmediateContext GetDeviceRemovedReason'''.split()
CTX = '''VSSetConstantBuffers PSSetShaderResources PSSetShader PSSetSamplers VSSetShader DrawIndexed Draw Map Unmap PSSetConstantBuffers
IASetInputLayout IASetVertexBuffers IASetIndexBuffer DrawIndexedInstanced DrawInstanced GSSetConstantBuffers GSSetShader IASetPrimitiveTopology
VSSetShaderResources VSSetSamplers Begin End GetData GSSetShaderResources GSSetSamplers OMSetRenderTargets OMSetRenderTargetsAndUnorderedAccessViews
OMSetBlendState OMSetDepthStencilState SOSetTargets DrawAuto DrawIndexedInstancedIndirect DrawInstancedIndirect Dispatch DispatchIndirect
RSSetState RSSetViewports RSSetScissorRects CopySubresourceRegion CopyResource UpdateSubresource CopyStructureCount ClearRenderTargetView
ClearUnorderedAccessViewUint ClearUnorderedAccessViewFloat ClearDepthStencilView GenerateMips ResolveSubresource ExecuteCommandList
HSSetShaderResources HSSetShader HSSetSamplers HSSetConstantBuffers DSSetShaderResources DSSetShader DSSetSamplers DSSetConstantBuffers
CSSetShaderResources CSSetUnorderedAccessViews CSSetShader CSSetSamplers CSSetConstantBuffers ClearState Flush FinishCommandList'''.split()
DXGI = '''Present ResizeBuffers ResizeTarget SetFullscreenState GetFullscreenState GetBuffer CreateSwapChain EnumAdapters EnumOutputs
GetDisplayModeList FindClosestMatchingMode MakeWindowAssociation GetContainingOutput'''.split()
FREE = ['D3D11CreateDevice', 'D3D11CreateDeviceAndSwapChain', 'CreateDXGIFactory', 'CreateDXGIFactory1', 'D3DCompile', 'D3DReflect']
AMBIG = {'Map', 'Unmap', 'Draw', 'Begin', 'End', 'GetData', 'Flush', 'GetBuffer', 'Present', 'Dispatch', 'ClearState'}
kind = {m: 'device' for m in DEV}; kind.update({m: 'context' for m in CTX}); kind.update({m: 'dxgi' for m in DXGI})
call = re.compile(r'(?:->|\.)(?:methods->|lpVtbl->|vtbl->)?(%s)\s*\(' % '|'.join(sorted(kind, key=len, reverse=True)))
free = re.compile(r'\b(%s)\s*\(' % '|'.join(FREE))
decl = re.compile(r'^\s*(virtual|typedef|extern|//)')
by_method = collections.Counter(); by_file = collections.defaultdict(collections.Counter); sites = []
for dp, _, fs in os.walk(os.path.join(root, 'src')):
    for f in fs:
        if not f.endswith(('.cpp', '.c', '.h')): continue
        p = os.path.join(dp, f); rel = os.path.relpath(p, root).replace('\\', '/')
        try: lines = open(p, encoding='utf-8', errors='replace').read().split('\n')
        except OSError: continue
        d3d = any('D3D11' in l or 'DXGI' in l or 'BSGraphics' in l for l in lines)
        for n, l in enumerate(lines, 1):
            if decl.match(l): continue
            for m in call.finditer(l):
                name = m.group(1)
                if name in AMBIG and not d3d: continue
                by_method[name] += 1; by_file[rel][name] += 1; sites.append((rel, n, name, kind[name]))
            for m in free.finditer(l):
                if l.rstrip().endswith(';') and re.match(r'^\s*(long|HRESULT|int|void)\b', l): continue
                by_method[m.group(1)] += 1; by_file[rel][m.group(1)] += 1; sites.append((rel, n, m.group(1), 'free'))
json.dump(sites, open(sys.argv[2], 'w'))
print('call sites: %d in %d files; distinct methods used: %d' % (len(sites), len(by_file), len(by_method)))
k = collections.Counter(s[3] for s in sites); print('by interface:', dict(k))
print('\nmethods:'); print(', '.join('%s %d' % x for x in by_method.most_common()))
print('\nfiles (top 40):')
for f, c in sorted(by_file.items(), key=lambda x: -sum(x[1].values()))[:40]: print('%4d  %s' % (sum(c.values()), f))
rng = collections.Counter()
for f, c in by_file.items():
    m = re.search(r'_(14[0-9a-f]{7})', f)
    if m: rng[m.group(1)[:5] + 'xxxx'] += sum(c.values())
print('\nby address range (64 KB... 1 MB buckets):'); print(', '.join('%s %d' % x for x in sorted(rng.items())))
