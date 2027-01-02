// Draws a loaded map: grouped instances, only what the camera can see, and sun shadow.
#pragma once
#include "engine/assets/map_file.h"
#include "engine/render/occlusion.h"
#include "engine/render/renderer.h"
#include <map>

class Scene {
public:
    bool init(Renderer& v, const MapCpu& m, std::string& error);
    bool beginDynamicShadow(Renderer& v, const Camera& cam, float outVp[16]);
    void endDynamicShadow(Renderer& v);
    void clearDynamicShadow() { hasDynShadow_ = false; }
    void draw(Renderer& v, const Camera& cam, const Light& light, int quality = 2);
    ID3D11ShaderResourceView* reflection() const { return srvR_.Get(); }
    static float study();
    int visiblePieces = 0, calls = 0;
    struct Change {
        float up = 0, turn = 0;
        Vec3 pivot, axis;
        bool gone = false, glows = false;
        Vec3 glow;
    };
    void changePiece(Renderer& v, int piece, const Change& now);
private:
    template <class T> using P = Microsoft::WRL::ComPtr<T>;

    struct Mesh {
        P<ID3D11Buffer> v, i;
        Vec3 center, half;
        float radius = 0;
        std::vector<SectionCpu> s;
    };

    struct Group {
        int mesh, section, material, light, shadow;
        std::vector<uint32_t> pieces;
    };

    struct PieceGpu {
        float m[12], light[20];
        int colors, texture, x, glow;
    };

    struct Piece {
        Vec3 center;
        float radius;
        bool gone = false;
        uint8_t detail = 0;
    };

    struct Moving {
        PieceGpu loaded;
        Vec3 center;
        TurnedBox box;
        Change now;
    };

    enum class Pass { Shadow, Depth, Color };
    void findVisible(const float vp[16], const Camera& cam, float width, int maxDetail);
    void drawGroups(Renderer& v, const std::vector<Group>& gs, Pass pass);
    void makeShadow(Renderer& v);
    std::vector<Mesh> meshes_;
    std::vector<Piece> pieces_;
    std::map<int, Moving> moving_;
    std::vector<TurnedBox> boxes_;
    Occlusion occlusion_;
    float seenFrom_[16]{};
    int seenDetail_ = -1;
    std::vector<Group> opaque_, transp_, sky_, effects_;
    std::vector<P<ID3D11ShaderResourceView>> tex_;
    std::vector<MaterialCpu> mat_;
    P<ID3D11VertexShader> vs_, vsS_, vsC_, vsE_;
    P<ID3D11PixelShader> ps_, psS_, psC_, psE_;
    P<ID3D11InputLayout> il_;
    P<ID3D11Buffer> cb_, inst_, place_;
    std::vector<P<ID3D11Buffer>> matCb_;
    std::vector<char> visible_;
    P<ID3D11SamplerState> sa_, sc_, sl_;
    P<ID3D11BlendState> blend_, added_;
    P<ID3D11DepthStencilState> writes_, reads_, shadowDs_;
    P<ID3D11RasterizerState> rs_, rsS_;
    P<ID3D11DepthStencilView> dsS_, dsSDyn_;
    P<ID3D11ShaderResourceView> srvS_, srvSDyn_, srvP_, srvC_, srvR_;
    float vpS_[16]{}, vpSDyn_[16]{};
    Vec3 sun_, sunColor_, indirect_, mn_, mx_;
    float fog_[12]{};
    bool shadowReady_ = false, hasDynShadow_ = false;
};
