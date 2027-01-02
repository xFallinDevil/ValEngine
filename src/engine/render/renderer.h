#pragma once
#include "engine/physics/collision.h"
#include <algorithm>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <string>
#include <vector>
#include <wrl/client.h>

inline constexpr float kGlows = -2;
struct Block {
    Box box;
    Vec3 color;
    float line = -.35f;
    int surface = 1;
};

struct Camera {
    Vec3 eye;
    float yaw = 0, tilt = 0, fovH = 103;
};

struct Light { float sun = 1, ambient = 1, exposure = 1, bloom = 1, open = 1; };

void cameraMatrix(const Camera& cam, float aspect, float m[16]);

class Renderer {
public:
    float sky[4] = {.45f, .6f, .78f, 1};
    bool init(HWND window);
    void resize(UINT w, UINT h);
    void show(UINT w, UINT h, float scale, bool stretchesWorld);
    float screenWidth() const { return float(screenW_); }
    float screenHeight() const { return float(screenH_); }
    float windowWidth() const { return float(windowW_); }
    float windowHeight() const { return float(windowH_); }
    bool isStretched() const { return screenW_ != windowW_ || screenH_ != windowH_; }
    void draw(const std::vector<Block>& blocks, const Camera& cam, const Light& light);
    bool targets();
    enum class Finish { Game, Raw, Soft, Ultra };
    struct PostOptions {
        float ssao = 0;       // 0..1 contact ambient occlusion strength
        float fxaa = 0;       // 0 or 1 edge smoothing
        float sharpen = 0;    // 0..1 RCAS contrast-adaptive sharpening
        bool brightPass = false;  // true: strict HDR bright-pass bloom (>1.0 linear) so dark walls/shadows never wash out
    };
    void close(float exposure, Finish finish = Finish::Game, float glow = 0, const PostOptions& post = {});
    void beginScreenColors(float exposure);
    void endScreenColors(float exposure);
    struct Room {
        ID3D11ShaderResourceView* picture = nullptr;
        float seen = 1;
        float aside = 0;
        float panels = 0, platform = 0;
        float cover = 1;
        float time = 0;
    };
    void room(const Room& r, float exposure);
    float width() const { return float(w_); }
    float height() const { return float(h_); }
    void clearDepth() { ctx_->ClearDepthStencilView(dsv_.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0, 0); }
    ID3D11ShaderResourceView* copyScene();
    void copyDepth(ID3D11ShaderResourceView*& z, ID3D11ShaderResourceView*& mark);
    ID3D11ShaderResourceView* readDepth(bool read);
    float aspect() const { return stretchesWorld_ ? screenWidth() / std::max(screenHeight(), 1.f) : windowWidth() / std::max(windowHeight(), 1.f); }
    bool present(bool vsync = false);
    bool saveBmp(const std::wstring& file);
    ID3D11Device* dev() const { return dev_.Get(); }
    ID3D11DeviceContext* ctx() const { return ctx_.Get(); }
    const std::string& error() const { return error_; }
private:
    template <class T> using P = Microsoft::WRL::ComPtr<T>;
    bool createTargets();
    void renew(bool isNewWindow);
    void toWindow();
    void flash(float exposure, bool brightPass);
    void ssaoPass(float strength);
    void wholeScreen(ID3D11PixelShader* ps, ID3D11RenderTargetView* target, ID3D11ShaderResourceView* a,
        ID3D11ShaderResourceView* b, float exposure, const float* color = nullptr, float time = 0, float cover = 1);
    static constexpr int kFlashes = 6;

    struct TargetC {
        P<ID3D11RenderTargetView> target;
        P<ID3D11ShaderResourceView> reads;
    } flash_[kFlashes][3], ssao_[2], post_;

    P<ID3D11PixelShader> psDownscale_, psBlur_, psSsao_, psSsaoBlur_, psPost_;
    P<ID3D11SamplerState> saC_;
    bool failed(HRESULT hr, const char* stage);
    P<ID3D11Device> dev_;
    P<ID3D11DeviceContext> ctx_;
    P<IDXGISwapChain1> sc_;
    P<ID3D11RenderTargetView> rtv_, rtvJ_, rtvScreen_, rtvNoHalo_;
    P<ID3D11ShaderResourceView> srvI_, srvScreen_, srvNoHalo_, srvCopy_, srvCopyZ_, srvMark_;
    P<ID3D11Texture2D> image_, copy_, copyZ_;
    P<ID3D11VertexShader> vsF_;
    P<ID3D11PixelShader> psF_, psToScreen_, psFromScreen_, psRoom_;
    P<ID3D11DepthStencilState> dsF_;
    P<ID3D11DepthStencilView> dsv_, dsvReads_;
    P<ID3D11ShaderResourceView> srvZ_;
    P<ID3D11VertexShader> vs_;
    P<ID3D11PixelShader> ps_;
    P<ID3D11Buffer> cb_;
    P<ID3D11RasterizerState> rs_;
    P<ID3D11DepthStencilState> ds_;
    P<ID3D11RenderTargetView> rtvWindow_;
    P<ID3D11ShaderResourceView> srvShown_;
    P<ID3D11PixelShader> psStretch_;
    UINT w_ = 0, h_ = 0, screenW_ = 0, screenH_ = 0, windowW_ = 0, windowH_ = 0, askedW_ = 0, askedH_ = 0;
    float scale_ = 1;
    bool stretchesWorld_ = false;
    bool tearing_ = false, noHalo_ = false;
    std::string error_;
};
