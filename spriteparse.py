import re
def parse(path):
    src=open(path).read()
    src=re.sub(r'//[^\n]*','',src); src=re.sub(r'/\*.*?\*/','',src,flags=re.S)
    out={}
    for mm in re.finditer(r'const\s+(uint8_t|uint16_t)\s+(\w+)\s*((?:\[\w*\])+)\s*=\s*\{(.*?)\};',src,re.S):
        typ,name,dims,body=mm.groups()
        nums=[int(x,0) for x in re.findall(r'0x[0-9a-fA-F]+|\d+',body)]
        d=[int(x) if x else None for x in re.findall(r'\[(\w*)\]',dims)]
        if len(d)==2: 
            n=d[1]; out[name]=(typ,[nums[i:i+n] for i in range(0,len(nums),n)])
        else: out[name]=(typ,nums)
    return out
if __name__=='__main__':
    s=parse('/home/claude/joe2/sprites.h')
    for k,(t,v) in s.items():
        if isinstance(v[0],list): print(k,t,'frames',len(v),'each',len(v[0]),'wh',v[0][:2])
        else: print(k,t,len(v), v[:2] if t=='uint8_t' else '')
