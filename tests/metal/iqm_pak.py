# Writes a pak with a machine gun that is an .iqm: a box on two joints, for
# metal.sh: Quake III has no model that bones move, but a mod can have one.
#   python3 iqm_pak.py <out.pk3>
import struct, sys, zipfile
P=[];T=[];N=[];BI=[];BW=[];tri=[]
def box(x0,x1,y,z,j):
    for ax in range(3):
        for s in (0,1):
            c=[(x0,x1),(-y,y),(-z,z)]
            n=[0,0,0]; n[ax]=1 if s else -1
            b=len(P); u,v=[a for a in range(3) if a!=ax]
            for du,dv in((0,0),(1,0),(1,1),(0,1)):
                p=[0,0,0]; p[ax]=c[ax][s]; p[u]=c[u][du]; p[v]=c[v][dv]
                P.append(p);T.append((du,dv));N.append(n);BI.append((j,1-j,0,0));BW.append((200,55,0,0))
            tri.extend([(b,b+1,b+2),(b,b+2,b+3),(b,b+2,b+1),(b,b+3,b+2)])
box(0,12,2,2,0);box(12,24,3,3,1)
text=b'\0body\0'+b'models/weapons2/machinegun/mgun.tga\0'+b'tag_barrel\0tag_flash\0idle\0'
o=lambda s:text.index(s)
while len(text)%4:text+=b'\0'
H=124; blobs=[]; off=[H]
def add(b):
    while len(b)%4:b+=b'\0'
    r=off[0]; blobs.append(b); off[0]+=len(b); return r
f=lambda rows,c:b''.join(struct.pack('<%d%s'%(len(r),c),*r) for r in rows)
ot=add(text); om=add(struct.pack('<6I',o(b'body'),o(b'models/'),0,len(P),0,len(tri)))
a=[(0,7,3,add(f(P,'f'))),(1,7,2,add(f(T,'f'))),(2,7,3,add(f(N,'f'))),(4,1,4,add(f(BI,'B'))),(5,1,4,add(f(BW,'B')))]
ova=add(b''.join(struct.pack('<5I',t,0,fm,s,of) for t,fm,s,of in a))
otr=add(f(tri,'I'))
J=[(o(b'tag_barrel'),-1,(0,0,0)),(o(b'tag_flash'),0,(24,0,0))]
oj=add(b''.join(struct.pack('<Ii10f',n,p,*t,0,0,0,1,1,1,1) for n,p,t in J))
opo=add(b''.join(struct.pack('<iI20f',p,0,*t,0,0,0,1,1,1,1,*([0]*10)) for n,p,t in J))
oan=add(struct.pack('<3IfI',o(b'idle'),0,1,10.0,1)); ofr=add(b'\0\0\0\0'); obo=add(struct.pack('<8f',-1,-4,-4,25,4,4,8,26))
h=b'INTERQUAKEMODEL\0'+struct.pack('<27I',2,off[0],0,len(text),ot,1,om,5,len(P),ova,len(tri),otr,0,2,oj,2,opo,1,oan,1,0,ofr,obo,0,0,0,0)
assert len(h)==H
z=zipfile.ZipFile(sys.argv[1],'w')
z.writestr('models/weapons2/machinegun/machinegun.md3',b'not a model, for the .iqm to be taken')
z.writestr('models/weapons2/machinegun/machinegun.iqm',h+b''.join(blobs))
z.close()
