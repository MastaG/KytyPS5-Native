# messages.py <font.ttf>: the app's own messages in the headset, drawn beforehand and packed as the emulator's menu is (overlayCode.h), for messages.inc.
# Needs Pillow. The font is Dear ImGui's Roboto-Medium.ttf (Apache 2.0), in the emulator's tree 3rdparty/imgui/misc/fonts.
import os,struct,sys
W,H=1600,400 # as wide in the view as a menu, 65 degrees: 25 pixels a degree
MESSAGES=[('ENDED','Game ended',''),('WAITING','Waiting for a game','')]

def draw(font,title,text):
    from PIL import Image,ImageChops,ImageDraw,ImageFont
    big,small=ImageFont.truetype(font,64),ImageFont.truetype(font,42); k=4
    card=Image.new('L',(W*k,H*k),0); d=ImageDraw.Draw(card); wide=int(max(d.textlength(title,big),d.textlength(text,small)))+160; high=260 if text else 180
    d.rounded_rectangle(((W-wide)//2*k,(H-high)//2*k,(W+wide)//2*k-1,(H+high)//2*k-1),24*k,fill=255); card=card.resize((W,H),Image.BOX)
    out=Image.merge('RGB',[card.point([v*c//255 for v in range(256)]) for c in (18,22,30)])
    for words,face,y,colour in ((title,big,H//2-(48 if text else 0),(255,255,255)),(text,small,H//2+50,(190,200,214))):
        ink=Image.new('L',(W,H),0); ImageDraw.Draw(ink).text((W//2,y),words,font=face,fill=255,anchor='mm')
        ink=ink.point([(v+8)//17*17 for v in range(256)]) # (16 steps of an edge are enough, and pack well)
        out=Image.composite(Image.new('RGB',(W,H),colour),out,ink)
    return b''.join(bytes((*p,a)) for p,a in zip(out.get_flattened_data() if hasattr(out,'get_flattened_data') else out.getdata(),card.tobytes())) # its edge lies on nothing: multiplied by alpha already

def pack(pixels,w,h): # as EncodeOverlay, without its steps for shadows and for text on nothing
    px=struct.unpack(f'<{w*h}I',pixels); n=w*h; out=bytearray([1]); table=[0]*64; before=0; i=0
    def run(step,most,k):
        k-=1
        if k<most: out.append(step|k); return
        out.append(step|most); k-=most
        while k>=0x80: out.append(k&0x7f|0x80); k>>=7
        out.append(k)
    while i<n:
        up=i
        while up<n and px[up]==(px[up-w] if up>=w else 0): up+=1
        same=i
        while same<n and px[same]==before: same+=1
        if up>i and up>=same: run(0xe0,15,up-i); i=up
        elif same>i: run(0xf0,11,same-i); i=same
        else:
            p=px[i]; place=((p*0x9e3779b1)&0xffffffff)>>26; r,g,b=(((p>>s)-(before>>s)+128&255)-128 for s in (0,8,16)); i+=1
            if table[place]==p: out.append(place)
            elif p>>24!=before>>24: out.append(0xfd); out+=struct.pack('<I',p)
            elif all(-2<=v<=1 for v in (r,g,b)): out.append(0x40|r+2<<4|g+2<<2|b+2)
            elif -32<=g<=31 and -8<=r-g<=7 and -8<=b-g<=7: out+=bytes((0x80|g+32,r-g+8<<4|b-g+8))
            else: out.append(0xfc); out+=struct.pack('<I',p)[:3]
            table[place]=p
        before=px[i-1]
    return bytes(out)

if __name__=='__main__':
    lines=[f'// Made by messages.py. Each packed as overlayCode.h says, {W} x {H}.',f'constexpr uint32_t MESSAGE_WIDTH = {W}, MESSAGE_HEIGHT = {H};']
    for name,title,text in MESSAGES:
        b=pack(draw(sys.argv[1],title,text),W,H); lines.append(f'// {title}{" / "+text if text else ""}\nconstexpr uint8_t MESSAGE_{name}[{len(b)}] = {{')
        lines+=['\t'+','.join(map(str,b[i:i+40]))+',' for i in range(0,len(b),40)]; lines.append('};'); print(name,len(b),'bytes')
    open(os.path.join(os.path.dirname(os.path.abspath(__file__)),'messages.inc'),'w',newline='\n').write('\n'.join(lines)+'\n')
