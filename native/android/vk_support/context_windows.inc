/* Pointer-free descriptors pass unchanged; all object arrays become native
 * interface pointers. Stage functions share SDK-defined signatures. */
static ID3D11DeviceContext*dc(X86Ctx*ctx){return (ID3D11DeviceContext*)self(ctx)->host;}
static void context_clear(X86Ctx*ctx){
    ID3D11DeviceContext *c = dc(ctx);
    if (c == g_imm_ctx_host && oa_rt_active()) {
        RtCmd *cmd = oa_rt_begin_cmd(0, NULL, NULL);
        cmd->op = RT_CMD_CLEAR_STATE;
        oa_rt_commit_cmd();
        return;
    }
    ID3D11DeviceContext_ClearState(c);
}
static void context_flush(X86Ctx*ctx){
    ID3D11DeviceContext *c = dc(ctx);
    if (c == g_imm_ctx_host) oa_rt_flush();
    ID3D11DeviceContext_Flush(c);
}
#define STAGE_FUNCS(S, ST) \
static void S##_buffers(X86Ctx*ctx){ \
    unsigned n=A(1);if(n>14)rt_fatal("constant buffer count"); \
    ID3D11DeviceContext*c=dc(ctx); \
    if(c==g_imm_ctx_host&&oa_rt_active()){oa_rt_enqueue_obj_array(RT_CMD_SET_CB,ST,A(0),n,A(2));return;} \
    ID3D11Buffer*v[14];for(unsigned i=0;i<n;i++)v[i]=(ID3D11Buffer*)host_object(ld32(A(2)+4*i)); \
    ID3D11DeviceContext_##S##SetConstantBuffers(c,A(0),n,v); \
} \
static void S##_resources(X86Ctx*ctx){ \
    unsigned n=A(1);if(n>128)rt_fatal("shader resource count"); \
    ID3D11DeviceContext*c=dc(ctx); \
    if(c==g_imm_ctx_host&&oa_rt_active()){oa_rt_enqueue_obj_array(RT_CMD_SET_SRV,ST,A(0),n,A(2));return;} \
    ID3D11ShaderResourceView*v[128];for(unsigned i=0;i<n;i++)v[i]=(ID3D11ShaderResourceView*)host_object(ld32(A(2)+4*i)); \
    ID3D11DeviceContext_##S##SetShaderResources(c,A(0),n,v); \
} \
static void S##_samplers(X86Ctx*ctx){ \
    unsigned n=A(1);if(n>16)rt_fatal("sampler count"); \
    ID3D11DeviceContext*c=dc(ctx); \
    if(c==g_imm_ctx_host&&oa_rt_active()){oa_rt_enqueue_obj_array(RT_CMD_SET_SMP,ST,A(0),n,A(2));return;} \
    ID3D11SamplerState*v[16];for(unsigned i=0;i<n;i++)v[i]=(ID3D11SamplerState*)host_object(ld32(A(2)+4*i)); \
    ID3D11DeviceContext_##S##SetSamplers(c,A(0),n,v); \
}
STAGE_FUNCS(VS, 0) STAGE_FUNCS(PS, 1) STAGE_FUNCS(GS, 2) STAGE_FUNCS(HS, 3) STAGE_FUNCS(DS, 4) STAGE_FUNCS(CS, 5)
#define SHADER_BIND(S,T,ST) static void S##_shader(X86Ctx*ctx){ \
    if(A(2))rt_fatal("dynamic shader class instances unqualified"); \
    ID3D11DeviceContext*c=dc(ctx); \
    if(c==g_imm_ctx_host&&oa_rt_active()){ \
        RtCmd*cmd=oa_rt_begin_cmd(0,NULL,NULL); \
        cmd->op=RT_CMD_SET_SHADER;cmd->stage=ST;cmd->p0=host_object(A(0)); \
        oa_rt_commit_cmd();return; \
    } \
    ID3D11DeviceContext_##S##SetShader(c,(T*)host_object(A(0)),NULL,0); \
}
SHADER_BIND(VS,ID3D11VertexShader,0) SHADER_BIND(PS,ID3D11PixelShader,1) SHADER_BIND(GS,ID3D11GeometryShader,2)
SHADER_BIND(HS,ID3D11HullShader,3) SHADER_BIND(DS,ID3D11DomainShader,4) SHADER_BIND(CS,ID3D11ComputeShader,5)
static void input_layout(X86Ctx*ctx){
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){RtCmd*cmd=oa_rt_begin_cmd(0,NULL,NULL);cmd->op=RT_CMD_IA_LAYOUT;cmd->p0=host_object(A(0));oa_rt_commit_cmd();return;}
    ID3D11DeviceContext_IASetInputLayout(c,(ID3D11InputLayout*)host_object(A(0)));
}
static void topology(X86Ctx*ctx){
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){RtCmd*cmd=oa_rt_begin_cmd(0,NULL,NULL);cmd->op=RT_CMD_IA_TOPOLOGY;cmd->u0=A(0);oa_rt_commit_cmd();return;}
    ID3D11DeviceContext_IASetPrimitiveTopology(c,A(0));
}
static void vertex_buffers(X86Ctx*ctx){
    unsigned n=A(1);if(n>32)rt_fatal("vertex buffer count");
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){
        if(!n)return;
        uint32_t ptr_bytes=((n*(uint32_t)sizeof(void*))+15u)&~15u;
        uint32_t vec_bytes=((n*4u)+15u)&~15u;
        uint32_t total=ptr_bytes+2u*vec_bytes;
        uint32_t off;
        RtCmd*cmd=oa_rt_begin_cmd(total,&off,NULL);
        uint8_t*dst=g_rt.slab+off;
        void**b=(void**)dst;
        for(unsigned i=0;i<n;i++)b[i]=A(2)?host_object(ld32(A(2)+4*i)):NULL;
        if(A(3))memcpy(dst+ptr_bytes,rt_ptr(A(3)),n*4u);else memset(dst+ptr_bytes,0,n*4u);
        if(A(4))memcpy(dst+ptr_bytes+vec_bytes,rt_ptr(A(4)),n*4u);else memset(dst+ptr_bytes+vec_bytes,0,n*4u);
        cmd->op=RT_CMD_IA_VBS;cmd->u0=A(0);cmd->u1=n;
        cmd->s.slab_off=off;cmd->s.size=total;cmd->s.arg0=ptr_bytes;cmd->s.arg1=ptr_bytes+vec_bytes;
        oa_rt_commit_cmd();
        return;
    }
    ID3D11Buffer*b[32];for(unsigned i=0;i<n;i++)b[i]=(ID3D11Buffer*)host_object(ld32(A(2)+4*i));
    ID3D11DeviceContext_IASetVertexBuffers(c,A(0),n,b,(const UINT*)rt_ptr(A(3)),(const UINT*)rt_ptr(A(4)));
}
static void index_buffer(X86Ctx*ctx){
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){RtCmd*cmd=oa_rt_begin_cmd(0,NULL,NULL);cmd->op=RT_CMD_IA_IB;cmd->p0=host_object(A(0));cmd->u0=A(1);cmd->u1=A(2);oa_rt_commit_cmd();return;}
    ID3D11DeviceContext_IASetIndexBuffer(c,(ID3D11Buffer*)host_object(A(0)),A(1),A(2));
}
static void raster_state(X86Ctx*ctx){
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){RtCmd*cmd=oa_rt_begin_cmd(0,NULL,NULL);cmd->op=RT_CMD_RS_STATE;cmd->p0=host_object(A(0));oa_rt_commit_cmd();return;}
    ID3D11DeviceContext_RSSetState(c,(ID3D11RasterizerState*)host_object(A(0)));
}
static void viewports(X86Ctx*ctx){
    ID3D11DeviceContext*c=dc(ctx);
    UINT n=A(0);uint32_t g=A(1);
    if(c==g_imm_ctx_host&&oa_rt_active()){
        uint32_t bytes=(n&&g)?n*(uint32_t)sizeof(D3D11_VIEWPORT):0;
        uint32_t off=0;
        RtCmd*cmd=oa_rt_begin_cmd(bytes,&off,NULL);
        if(bytes)memcpy(g_rt.slab+off,rt_ptr(g),bytes);
        cmd->op=RT_CMD_RS_VIEWPORTS;cmd->u0=n;cmd->flags=(g!=0);cmd->s.slab_off=off;cmd->s.size=bytes;
        oa_rt_commit_cmd();return;
    }
    ID3D11DeviceContext_RSSetViewports(c,n,g?(const D3D11_VIEWPORT*)rt_ptr(g):NULL);
}
static void scissors(X86Ctx*ctx){
    ID3D11DeviceContext*c=dc(ctx);
    UINT n=A(0);uint32_t g=A(1);
    if(c==g_imm_ctx_host&&oa_rt_active()){
        uint32_t bytes=(n&&g)?n*(uint32_t)sizeof(D3D11_RECT):0;
        uint32_t off=0;
        RtCmd*cmd=oa_rt_begin_cmd(bytes,&off,NULL);
        if(bytes)memcpy(g_rt.slab+off,rt_ptr(g),bytes);
        cmd->op=RT_CMD_RS_SCISSORS;cmd->u0=n;cmd->flags=(g!=0);cmd->s.slab_off=off;cmd->s.size=bytes;
        oa_rt_commit_cmd();return;
    }
    ID3D11DeviceContext_RSSetScissorRects(c,n,g?(const D3D11_RECT*)rt_ptr(g):NULL);
}
static void blend_state(X86Ctx*ctx){
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){
        RtCmd*cmd=oa_rt_begin_cmd(0,NULL,NULL);
        cmd->op=RT_CMD_OM_BLEND;cmd->p0=host_object(A(0));cmd->u0=A(2);cmd->flags=(A(1)!=0);
        if(A(1))memcpy(cmd->f,rt_ptr(A(1)),16);
        oa_rt_commit_cmd();return;
    }
    ID3D11DeviceContext_OMSetBlendState(c,(ID3D11BlendState*)host_object(A(0)),A(1)?(const FLOAT*)rt_ptr(A(1)):NULL,A(2));
}
static void depth_state(X86Ctx*ctx){
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){RtCmd*cmd=oa_rt_begin_cmd(0,NULL,NULL);cmd->op=RT_CMD_OM_DEPTH;cmd->p0=host_object(A(0));cmd->u0=A(1);oa_rt_commit_cmd();return;}
    ID3D11DeviceContext_OMSetDepthStencilState(c,(ID3D11DepthStencilState*)host_object(A(0)),A(1));
}
static void update_subresource(X86Ctx*ctx){
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){
        Object*r=object(A(0));
        if(r->kind==BUFFER&&A(3)){
            D3D11_BUFFER_DESC desc;
            ID3D11Buffer_GetDesc((ID3D11Buffer*)r->host,&desc);
            const uint32_t*box=A(2)?(const uint32_t*)rt_ptr(A(2)):NULL;
            uint32_t b_off=box?box[0]:0;
            if(b_off>=desc.ByteWidth)return;
            if(!box||box[3]>=box[0]){
                uint32_t bytes=box?(box[3]-box[0]):desc.ByteWidth;
                if(bytes>desc.ByteWidth-b_off)bytes=desc.ByteWidth-b_off;
                uint32_t hdr=box?32u:0u;
                uint32_t total=hdr+((bytes+15u)&~15u);
                uint32_t off;
                RtCmd*cmd=oa_rt_begin_cmd(total?total:16u,&off,NULL);
                if(box)memcpy(g_rt.slab+off,box,sizeof(D3D11_BOX));
                if(bytes)memcpy(g_rt.slab+off+hdr,rt_ptr(A(3)),bytes);
                cmd->op=RT_CMD_UPDATE_SUBRESOURCE_BUF;cmd->p0=r->host;cmd->u0=A(1);
                cmd->u1=A(4);cmd->u2=A(5);cmd->flags=(box!=NULL);
                cmd->s.slab_off=off;cmd->s.size=total;cmd->s.arg0=hdr;
                oa_rt_commit_cmd();
                return;
            }
        }
        oa_rt_flush();
    }
    ID3D11DeviceContext_UpdateSubresource(c,(ID3D11Resource*)host_object(A(0)),A(1),A(2)?(const D3D11_BOX*)rt_ptr(A(2)):NULL,rt_ptr(A(3)),A(4),A(5));
}
static void copy_resource(X86Ctx*ctx){
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){RtCmd*cmd=oa_rt_begin_cmd(0,NULL,NULL);cmd->op=RT_CMD_COPY_RESOURCE;cmd->p0=host_object(A(0));cmd->p1=host_object(A(1));oa_rt_commit_cmd();return;}
    ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)host_object(A(0)),(ID3D11Resource*)host_object(A(1)));
}
static void draw(X86Ctx*ctx){
    __atomic_add_fetch(&oa_draws,1,__ATOMIC_RELAXED);
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){RtCmd*cmd=oa_rt_begin_cmd(0,NULL,NULL);cmd->op=RT_CMD_DRAW;cmd->u0=A(0);cmd->u1=A(1);oa_rt_commit_cmd_wake();}
    else ID3D11DeviceContext_Draw(c,A(0),A(1));
    static unsigned n;if(++n<=3)rt_log("MILESTONE actual original Draw vertices=%u",A(0));
}
static void draw_indexed(X86Ctx*ctx){
    __atomic_add_fetch(&oa_draws,1,__ATOMIC_RELAXED);
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){RtCmd*cmd=oa_rt_begin_cmd(0,NULL,NULL);cmd->op=RT_CMD_DRAW_INDEXED;cmd->u0=A(0);cmd->u1=A(1);cmd->u2=A(2);oa_rt_commit_cmd_wake();}
    else ID3D11DeviceContext_DrawIndexed(c,A(0),A(1),(INT)A(2));
    static unsigned n;if(++n<=3)rt_log("MILESTONE actual original DrawIndexed indices=%u",A(0));
}
static void draw_instanced(X86Ctx*ctx){
    __atomic_add_fetch(&oa_draws,1,__ATOMIC_RELAXED);
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){RtCmd*cmd=oa_rt_begin_cmd(0,NULL,NULL);cmd->op=RT_CMD_DRAW_INSTANCED;cmd->u0=A(0);cmd->u1=A(1);cmd->u2=A(2);cmd->u3=A(3);oa_rt_commit_cmd_wake();return;}
    ID3D11DeviceContext_DrawInstanced(c,A(0),A(1),A(2),A(3));
}
static void draw_indexed_instanced(X86Ctx*ctx){
    __atomic_add_fetch(&oa_draws,1,__ATOMIC_RELAXED);
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){RtCmd*cmd=oa_rt_begin_cmd(0,NULL,NULL);cmd->op=RT_CMD_DRAW_INDEXED_INSTANCED;cmd->u0=A(0);cmd->u1=A(1);cmd->u2=A(2);cmd->u3=A(3);cmd->u32[0]=A(4);oa_rt_commit_cmd_wake();return;}
    ID3D11DeviceContext_DrawIndexedInstanced(c,A(0),A(1),A(2),(INT)A(3),A(4));
}

static void copy_subresource_region(X86Ctx*ctx){
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){
        uint32_t bytes=A(7)?(uint32_t)sizeof(D3D11_BOX):0,off=0;
        RtCmd*cmd=oa_rt_begin_cmd(bytes,&off,NULL);
        if(bytes)memcpy(g_rt.slab+off,rt_ptr(A(7)),bytes);
        cmd->op=RT_CMD_COPY_SUBRESOURCE_REGION;cmd->p0=host_object(A(0));cmd->p1=host_object(A(5));
        cmd->u0=A(1);cmd->u1=A(2);cmd->u2=A(3);cmd->u3=A(4);
        cmd->flags=(A(7)!=0);cmd->s.slab_off=off;cmd->s.size=bytes;cmd->s.arg0=A(6);
        oa_rt_commit_cmd();return;
    }
    ID3D11DeviceContext_CopySubresourceRegion(c,(ID3D11Resource*)host_object(A(0)),A(1),A(2),A(3),A(4),(ID3D11Resource*)host_object(A(5)),A(6),A(7)?(const D3D11_BOX*)rt_ptr(A(7)):NULL);
}
static void resolve_subresource(X86Ctx*ctx){
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){RtCmd*cmd=oa_rt_begin_cmd(0,NULL,NULL);cmd->op=RT_CMD_RESOLVE_SUBRESOURCE;cmd->p0=host_object(A(0));cmd->p1=host_object(A(2));cmd->u0=A(1);cmd->u1=A(3);cmd->u2=A(4);oa_rt_commit_cmd();return;}
    ID3D11DeviceContext_ResolveSubresource(c,(ID3D11Resource*)host_object(A(0)),A(1),(ID3D11Resource*)host_object(A(2)),A(3),A(4));
}
static void generate_mips(X86Ctx*ctx){
    ID3D11DeviceContext*c=dc(ctx);
    if(c==g_imm_ctx_host&&oa_rt_active()){RtCmd*cmd=oa_rt_begin_cmd(0,NULL,NULL);cmd->op=RT_CMD_GENERATE_MIPS;cmd->p0=host_object(A(0));oa_rt_commit_cmd();return;}
    ID3D11DeviceContext_GenerateMips(c,(ID3D11ShaderResourceView*)host_object(A(0)));
}
