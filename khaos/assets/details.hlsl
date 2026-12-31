// Interior material helpers. Pixel stage, linear colours, no bound resources.
float interiorGrain(float2 p) {
    float3 q = frac(float3(p.xyx) * float3(.1031,.1147,.0973));
    q += dot(q, q.yzx + 31.62);
    return frac((q.x+q.y)*q.z);
}

// A margin, quiet ruled lines, irregular groups of ink strokes and a cup ring.
float3 journalPaper(float2 uv, float3 paper) {
    float2 p = uv / float2(.176,.232);
    float u = frac(p.x), v = p.y;
    float row = v*23;
    float y = frac(row);
    float2 aa = max(fwidth(p),.0001);
    float rule = 1-smoothstep(.018,.018+23*aa.y,abs(y-.76));
    float margin = 1-smoothstep(.003,.003+aa.x,abs(u-.138));
    float fade = saturate(1-15*aa.y);
    float seed = interiorGrain(float2(floor(p.x),floor(row)));
    float x = p.x*52+seed*3;
    float curve = .46+.14*sin(x*2.8)+.091*sin(x*5+row*.14);
    float ink = 1-smoothstep(.05,.085+23*aa.y,abs(y-curve));
    ink *= step(.19,seed)*step(.17,u)*step(u,.5+.43*seed)*step(2,row)*step(row,20);
    ink *= step(.12,frac(x*.096+seed));
    float ring = abs(length(uv-float2(.296,.18))-.035);
    float stain = 1-smoothstep(.0003,.0026+fwidth(uv.x),ring);
    float fold = smoothstep(.0,.074,abs(p.x-1));
    return paper * (.66+.34*fold) * (1-.27*stain) * (1-.75*ink*fade)
        * (1-fade*(float3(.14,.09,.05)*rule+float3(.07,.28,.25)*margin));
}

// A faded souvenir print: sun, receding ridges and conifers reflected in a lake.
float3 souvenirPrint(float2 p, float3 tint) {
    float2 q = float2(p.x, .61-abs(.61-p.y));
    float y = q.y, x = q.x;
    float ridge = .4+.13*sin(6*x)+.04*cos(18*x)+.02*sin(44*x);
    float luma = .87-.29*y;
    if (length((q-float2(.63,.23))*float2(.82,1))<.074) luma=1;
    if (y>ridge) luma=.39;
    if (y>.51+.039*sin(9*x)+.04*cos(14*x)) luma=.22;
    float weft = x*21;
    float tree = .59-(.06+.28*abs(x-.56))*(.6+.6*interiorGrain(float2(floor(weft),7)));
    if (y>tree && abs(frac(weft)-.5)<(y-tree)*2.7) luma=.072;
    if (p.y>.61) luma=.27+.36*luma+.08*sin(235*p.y+sin(11*x));
    return tint * (.06+luma+.09*interiorGrain(floor(p*150)));
}

float3 wovenThrow(float2 uv, float3 wool) {
    float2 weft = uv*float2(5.8,4.65);
    float2 w = max(fwidth(weft),.0001);
    float2 d = abs(frac(weft)-.5);
    float2 band = 1-smoothstep(.108,.108+w,d);
    float2 stripe = (1-smoothstep(.019,.019+w,abs(d-.185)))*saturate(1-3*w);
    float3 plaid = wool*(1-.32*band.x)*(1-.32*band.y)+float3(.115,.075,.038)*(stripe.x+stripe.y);
    float turn = 1-smoothstep(.207,.22,uv.y);
    float seam = 1-smoothstep(.002,.005+fwidth(uv.y),abs(.207-uv.y));
    float weave = sin(uv.x*487)*sin(uv.y*503)*saturate(1-240*fwidth(uv.x));
    return lerp(plaid,plaid*1.34+.044,turn)*(1+.11*weave-.39*seam);
}
