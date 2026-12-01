#pragma once

#ifndef FUNCTIONINSPECTVISITOR_H
#define FUNCTIONINSPECTVISITOR_H

#include "ASTNodeVisitor.h"

class FunctionInspectVisitor : public ASTNodeVisitor
{
public:
	bool foundFunctionCall;

	FunctionInspectVisitor() : foundFunctionCall(false) { }

	virtual void Visit(ExpressionFnCallNode *node)
	{
		foundFunctionCall = true;

		ASTNodeVisitor::Visit(node);
	}

	virtual void Visit(ExpressionIdentifierNode *node)
	{
		if (node->val != nullptr && (*node->val == "#D" || *node->val == "#E"))
			foundFunctionCall = true;

		ASTNodeVisitor::Visit(node);
	}

	template<class T>
	void Visit(T *node)
	{
		ASTNodeVisitor::Visit(node);
	}
};


#endif
